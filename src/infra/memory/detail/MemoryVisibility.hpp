//
// MemoryVisibility.hpp — 内存可观测层(统计/泄漏/跟踪).
//
// 自 2026-11-30 重构:
//   * 基准计时机制拆分至 impl/MemoryBench.hpp;
//   * AllocatorRuntimeStatsSnapshot 下放至 impl/MemoryCommon.hpp;
//   * MemoryTracker 由"全局单锁"改造为 16 分片: 存活/已释放映射、统计、
//     时间线与问题记录全部按指针哈希分片, 消除 debug 构建多线程分配时
//     的全局互斥串行化.
//
// 本头文件仅被需要完整观测能力的上层(如 MemoryAllocator.hpp 门面)包含;
// 页分配器/中央池等内核头不再依赖本文件.
//

#ifndef PICTOR_MEMORYVISIBILITY_HPP
#define PICTOR_MEMORYVISIBILITY_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <infra/functions/FileWriter.hpp>

#include <infra/memory/detail/MemoryBench.hpp>
#include <infra/memory/detail/MemoryCommon.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>

// ============================================================================
// 命名空间: 本文件是 detail/ 实现头, 全部符号位于 infra::impl(与同目录
// 其余实现头一致). 公共门面 MemoryAllocator.hpp 以 impl:: 限定名引用
// MemoryTracker / MemoryStatisticsObserver.
// ============================================================================
namespace infra::impl{

// P2: tracker/观察者的字符串与容器全部走元数据预算(监控隔离) ——
// 与游戏堆零交集、受 Observer 预算约束、分配期抑制自观测.
using TimelineString = std::basic_string<char, std::char_traits<char>,
                                         ObserverAllocator<char, impl::EMetadataCategory::TrackerTimeline>>;
using IssueString = std::basic_string<char, std::char_traits<char>,
                                      ObserverAllocator<char, impl::EMetadataCategory::TrackerIssues>>;

struct LeakRecord {
    size_t          Size         = 0;
    size_t          Alignment    = 0;
    uint64_t        AllocationId = 0;
    uint64_t        Timestamp    = 0;
    std::uint32_t   FrameIndex   = 0;
    std::uint32_t   ResourceId   = 0;
    std::thread::id ThreadId     = std::this_thread::get_id();
};

class MemoryLeakDetectorObserver {
public:
    /**
     * @brief 消费分配器事件并维护存活分配映射.
     * @param Event const MemoryEvent&  分配器管线发出的事件.
     * @usage 在需要泄漏跟踪时绑定此观测器.
     * @note 必须在任何分配发生之前绑定; 中途绑定会使此前经 turbo 快路径
     *       分配的块不在统计口径内, 释放时产生"未知指针".
     */
    void onMemoryEvent(const MemoryEvent &Event) {
        EventEmitScope Scope;
        if (Event.Type == MemoryEventType::Allocate) {
            LeakRecord Record;
            Record.Size         = Event.Size;
            Record.Alignment    = Event.Alignment;
            Record.AllocationId = Event.AllocationId;
            Record.Timestamp    = Event.Timestamp;
            Record.FrameIndex   = Event.FrameIndex;
            Record.ResourceId   = Event.ResourceId;
            Record.ThreadId     = Event.ThreadId;

            std::lock_guard Lock(Mutex);
            LiveAllocations[Event.UserPtr] = Record;
            return;
        }

        if (Event.Type == MemoryEventType::Deallocate) {
            std::lock_guard Lock(Mutex);
            LiveAllocations.erase(Event.UserPtr);
        }
    }

    /**
     * @brief 检查是否仍有存活的分配.
     * @usage 在关闭断言之前使用很有帮助.
     * @return 不存在泄漏 Record 时为 true.
     */
    [[nodiscard]] bool isEmpty() const {
        std::lock_guard Lock(Mutex);
        return LiveAllocations.empty();
    }

    /**
     * @brief 获取已跟踪的存活分配数量.
     * @usage 用于泄漏报告摘要输出.
     * @return size_t  存活分配 Record 数量.
     */
    [[nodiscard]] size_t getLeakCount() const {
        std::lock_guard Lock(Mutex);
        return LiveAllocations.size();
    }

    /**
     * @brief 构建用于报告的稳定泄漏快照.
     * @usage 在帧结束或进程关闭时调用, 以打印未解决的分配.
     * @return std::vector<std::pair<void*, LeakRecord>>  当前泄漏记录的副本.
     */
    [[nodiscard]] std::vector<std::pair<void *, LeakRecord> > getLeakSnapshot() const {
        // 抑制事件发射: 快照 vector 自身经被替换的全局 new 分配时会广播
        // Allocate 事件, 被本观测器记录为"存活分配"(幽灵泄漏), 污染报告.
        EventEmitScope Suppress;
        std::vector<std::pair<void *, LeakRecord> > Leaks;
        for (;;) {
            std::unique_lock Lock(Mutex);
            const auto Required = LiveAllocations.size();
            if (Required <= Leaks.capacity()) {
                for (const auto &[Ptr, Record] : LiveAllocations) {
                    // L6 修复: 过滤条件本意是跳过空指针键, 而非与快照缓冲地址
                    // (Leaks.data())比较(那个比较会误丢地址恰好重合的条目).
                    if (Ptr != nullptr) Leaks.emplace_back(Ptr, Record);
                }
                return Leaks;
            }
            Lock.unlock();
            Leaks.reserve(Required < Leaks.max_size() / 2 ? Required * 2 : Required);
        }
    }

    /**
     * @brief 将当前未解决的泄漏打印到输出流.
     * @param Output  std::ostream&  用于文本泄漏报告的目标流.
     * @usage 在关闭边界显式调用, 而不是依赖析构函数.
     * @return bool  存在泄漏并已打印时为 true.
     */
    [[nodiscard]] bool reportLeaks(std::ostream &Output) const {
        // 报告路径整体抑制事件发射: getLeakSnapshot 的快照 vector 与
        // 本函数向 Output 写入时触发的缓冲分配都不得被本观测器计账为
        // "存活分配"(幽灵泄漏).
        EventEmitScope Suppress;
        const auto Leaks = getLeakSnapshot();
        if (Leaks.empty()) {
            Output << "[MemoryLeakDetector] no live allocations.\n";
            return false;
        }

        Output << "[MemoryLeakDetector] unresolved allocations=" << Leaks.size() << "\n";
        for (const auto &[Ptr, Record]: Leaks) {
            Output << "  ptr=" << Ptr
                << " size=" << Record.Size
                << " align=" << Record.Alignment
                << " allocId=" << Record.AllocationId
                << " frame=" << Record.FrameIndex
                << " resource=" << Record.ResourceId
                << "\n";
        }

        return true;
    }

private:
    mutable std::mutex                     Mutex;
    std::unordered_map<
        void *, LeakRecord,
        std::hash<void *>, std::equal_to<void *>,
        ObserverAllocator<std::pair<void *const, LeakRecord>, impl::EMetadataCategory::LeakDetector>> LiveAllocations;
};


struct MemoryStatisticsSnapshot {
    uint64_t AllocateCount        = 0;
    uint64_t DeallocateCount      = 0;
    uint64_t ThreadCacheHitCount  = 0;
    uint64_t ThreadCacheMissCount = 0;
    uint64_t CentralFetchCount    = 0;
    uint64_t CentralReturnCount   = 0;
    uint64_t OsAllocateCount      = 0;
    uint64_t OsReleaseCount       = 0;
    // @note 以下四项仅统计已投递事件，VM 操作总量见 getVirtualMemoryStatistics()。
    uint64_t ReserveCount         = 0;
    uint64_t CommitCount          = 0;
    uint64_t DecommitCount        = 0;
    uint64_t ReleaseCount         = 0;
    uint64_t GuardCorruptionCount = 0;
    uint64_t UseAfterFreeCount    = 0;
    uint64_t DoubleFreeCount      = 0;
    uint64_t HeapCorruptionCount  = 0;
    size_t   CurrentBytes         = 0;
    size_t   PeakBytes            = 0;
};

/**
 * @brief 轻量统计观察者：per-thread 桶计数 + 读时聚合.
 * @note 计数按线程哈希写入独立桶(64 桶), 热路径上没有共享计数器竞争；
 *       桶本身为原子计数: 线程哈希冲突时多个线程可能落到同一桶,
 *       原子 fetch_add 保证不丢计数(代价仅为冲突时的 cache-line 竞争).
 *       按地址分片记录本统计区间观察到的请求尺寸；未配对释放只增加事件计数。
 *       getSnapshot() 分别读取原子桶(结果可能略滞后),
 *       不保证精确时刻一致性.reset() 需在无并发分配活动时调用(帧边界/
 *       测试检查点), 否则可能丢失进行中的计数.
 */
class MemoryStatisticsObserver {
public:
    static constexpr size_t ThreadBucketCount = 64;

    /**
     * @brief 消费一个内存事件并更新聚合计数器.
     * @param event const MemoryEvent&  分配器管线发出的事件.
     * @usage 将此观测器绑定到 AllocatorFacade 事件总线以获取运行时指标.
     */
    void onMemoryEvent(const MemoryEvent &event) {
        const size_t Bucket = getThreadBucketIndex();
        switch (event.Type) {
            case MemoryEventType::Allocate: {
                Counts[CounterAllocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                if (event.UserPtr) {
                    EventEmitScope Scope;
                    auto &Shard = shardFor(event.UserPtr);
                    std::lock_guard Lock(Shard.Mutex);
                    auto &Previous = Shard.Sizes[event.UserPtr];
                    if (event.Size >= Previous) {
                        const auto Delta = event.Size - Previous;
                        updatePeak(CurrentBytes.fetch_add(Delta, std::memory_order_relaxed) + Delta);
                    } else {
                        CurrentBytes.fetch_sub(Previous - event.Size, std::memory_order_relaxed);
                    }
                    Previous = event.Size;
                }
                if (event.FromOS) {
                    Counts[CounterOsAllocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                }
                break;
            }

            case MemoryEventType::Deallocate:
                Counts[CounterDeallocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                if (event.UserPtr) {
                    EventEmitScope Scope;
                    auto &Shard = shardFor(event.UserPtr);
                    std::lock_guard Lock(Shard.Mutex);
                    auto Found = Shard.Sizes.find(event.UserPtr);
                    if (Found != Shard.Sizes.end()) {
                        CurrentBytes.fetch_sub(Found->second, std::memory_order_relaxed);
                        Shard.Sizes.erase(Found);
                    }
                }
                if (event.FromOS) {
                    Counts[CounterOsRelease][Bucket].fetch_add(1, std::memory_order_relaxed);
                }
                break;

            case MemoryEventType::ThreadCacheHit:
                Counts[CounterThreadCacheHit][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::ThreadCacheMiss:
                Counts[CounterThreadCacheMiss][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::CentralFetch:
                Counts[CounterCentralFetch][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::CentralReturn:
                Counts[CounterCentralReturn][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::Reserve:
                Counts[CounterReserve][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::Commit:
                Counts[CounterCommit][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::Decommit:
                Counts[CounterDecommit][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::Release:
                Counts[CounterRelease][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::GuardCorruption:
                Counts[CounterGuardCorruption][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::UseAfterFree:
                Counts[CounterUseAfterFree][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::DoubleFree:
                Counts[CounterDoubleFree][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            case MemoryEventType::HeapCorruption:
                Counts[CounterHeapCorruption][Bucket].fetch_add(1, std::memory_order_relaxed);
                break;

            default:
                break;
        }
    }

    /**
     * @brief 构建不可变的统计快照, 定期轮询以用于 HUD/遥测输出
     * @return MemoryStatisticsSnapshot  当前累积的计数器.
     */
    [[nodiscard]] MemoryStatisticsSnapshot getSnapshot() const noexcept {
        MemoryStatisticsSnapshot Value;
        Value.AllocateCount        = getSumCounter(CounterAllocate);
        Value.DeallocateCount      = getSumCounter(CounterDeallocate);
        Value.ThreadCacheHitCount  = getSumCounter(CounterThreadCacheHit);
        Value.ThreadCacheMissCount = getSumCounter(CounterThreadCacheMiss);
        Value.CentralFetchCount    = getSumCounter(CounterCentralFetch);
        Value.CentralReturnCount   = getSumCounter(CounterCentralReturn);
        Value.OsAllocateCount      = getSumCounter(CounterOsAllocate);
        Value.OsReleaseCount       = getSumCounter(CounterOsRelease);
        Value.ReserveCount         = getSumCounter(CounterReserve);
        Value.CommitCount          = getSumCounter(CounterCommit);
        Value.DecommitCount        = getSumCounter(CounterDecommit);
        Value.ReleaseCount         = getSumCounter(CounterRelease);
        Value.GuardCorruptionCount = getSumCounter(CounterGuardCorruption);
        Value.UseAfterFreeCount    = getSumCounter(CounterUseAfterFree);
        Value.DoubleFreeCount      = getSumCounter(CounterDoubleFree);
        Value.HeapCorruptionCount  = getSumCounter(CounterHeapCorruption);
        Value.CurrentBytes         = CurrentBytes.load(std::memory_order_relaxed);
        Value.PeakBytes            = PeakBytes.load(std::memory_order_relaxed);
        return Value;
    }

    /**
     * @brief 重置全部计数(含峰值), 开始新的统计区间.
     * @usage 在帧边界/测试检查点调用.
     * @note 调用方必须保证此时没有并发分配活动, 否则进行中的计数会丢失.

     */
    void reset() noexcept {
        EventEmitScope Scope;
        for (auto &Shard : SizeShards) Shard.Sizes.clear();
        for (auto &Counter: Counts) {
            for (auto &Bucket: Counter) {
                Bucket.store(0, std::memory_order_relaxed);
            }
        }

        CurrentBytes.store(0, std::memory_order_relaxed);
        PeakBytes.store(0, std::memory_order_relaxed);
    }

private:
    enum CounterIndex : size_t {
        CounterAllocate = 0,
        CounterDeallocate,
        CounterThreadCacheHit,
        CounterThreadCacheMiss,
        CounterCentralFetch,
        CounterCentralReturn,
        CounterOsAllocate,
        CounterOsRelease,
        CounterReserve,
        CounterCommit,
        CounterDecommit,
        CounterRelease,
        CounterGuardCorruption,
        CounterUseAfterFree,
        CounterDoubleFree,
        CounterHeapCorruption,
        CounterCount
    };

    [[nodiscard]] static size_t getThreadBucketIndex() noexcept {
        thread_local const size_t Hash =
            std::hash<std::thread::id>{}(std::this_thread::get_id());
        return Hash % ThreadBucketCount;
    }

    [[nodiscard]] uint64_t getSumCounter(const CounterIndex Index) const noexcept {
        uint64_t Sum = 0;
        for (const auto &Bucket: Counts[Index]) {
            Sum += Bucket.load(std::memory_order_relaxed);
        }
        return Sum;
    }

    void updatePeak(const size_t Current) noexcept {
        size_t peak    = PeakBytes.load(std::memory_order_relaxed);
        while (Current > peak && !PeakBytes.compare_exchange_weak(peak, Current, std::memory_order_relaxed)) {
        }
    }

    struct SizeShard {
        std::mutex Mutex;
        std::unordered_map<
            void *, size_t,
            std::hash<void *>, std::equal_to<void *>,
            ObserverAllocator<std::pair<void *const, size_t>, impl::EMetadataCategory::StatsObserver>> Sizes;
    };
    std::array<SizeShard, 16> SizeShards;

    SizeShard &shardFor(void *Ptr) noexcept {
        return SizeShards[(reinterpret_cast<std::uintptr_t>(Ptr) >> 4) % SizeShards.size()];
    }

    std::array<std::array<std::atomic<std::uint64_t>, ThreadBucketCount>, CounterCount> Counts = {};
    std::atomic<size_t>                                                                    CurrentBytes = 0;
    std::atomic<size_t>                                                                    PeakBytes    = 0;
};


inline constexpr size_t MemoryTrackerUnknownSize               = std::numeric_limits<size_t>::max();
inline constexpr size_t MemoryTrackerDefaultMaxTimelineEntries = 10000;
// P3: 存活映射软限(超限降级 count-only, 只计数不保留逐块明细)与问题上限.
inline constexpr size_t MemoryTrackerDefaultActiveSoftLimitBytes = 8u * 1024u * 1024u;
inline constexpr size_t MemoryTrackerDefaultIssuesSoftLimit      = 4096;

enum class EHookAllocationOp : uint8_t {
    New,
    Delete,
    NewArray,
    DeleteArray,
    Malloc,
    Free,
    Calloc,
    Realloc,
    AlignedNew,
    AlignedDelete,
    Unknown,
};

using ELegacyAllocOp                      = EHookAllocationOp;
inline constexpr size_t LegacyUnknownSize = MemoryTrackerUnknownSize;

/**
 * @brief 将 Hook 操作枚举转换为可读名称(供报告与时间线复用).
 * @param Op HookAllocationOp 操作类型
 * @return 静态字符串名称
 */
[[nodiscard]] inline const char *hookOpName(const EHookAllocationOp Op) noexcept {
    switch (Op) {
        case EHookAllocationOp::New:
            return "new";
        case EHookAllocationOp::Delete:
            return "delete";
        case EHookAllocationOp::NewArray:
            return "new[]";
        case EHookAllocationOp::DeleteArray:
            return "delete[]";
        case EHookAllocationOp::Malloc:
            return "malloc";
        case EHookAllocationOp::Free:
            return "free";
        case EHookAllocationOp::Calloc:
            return "calloc";
        case EHookAllocationOp::Realloc:
            return "realloc";
        case EHookAllocationOp::AlignedNew:
            return "aligned_new";
        case EHookAllocationOp::AlignedDelete:
            return "aligned_delete";
        default:
            return "unknown";
    }
}

enum class EMemoryIssueType : uint8_t {
    DoubleAllocation,
    DoubleFree,
    InvalidFree,
    MismatchedFreeFunction,
    SizeMismatch,
    AlignmentMismatch,
    GuardCorruption,
    UseAfterFree,
    ValidationError,
    HeapCorruption,
    AllocationFailure,
    ReallocFailure,
};

struct MemoryPayloadPreview {
    size_t      CapturedBytes = 0;
    size_t      OriginalBytes = 0;
    IssueString Hex;
};

struct TraceRecord {
    TimelineString Name;
    TimelineString Source;
    uint64_t       TimestampUs  = 0;
    std::uint32_t  ThreadId     = 0;
    std::uintptr_t Address      = 0;
    size_t         Size         = 0;
    size_t         Alignment    = 0;
    uint64_t       AllocationId = 0;
    std::uint32_t  ResourceId   = 0;
};

struct MemoryIssueRecord {
    EMemoryIssueType      Type        = EMemoryIssueType::InvalidFree;
    EHookAllocationOp     Operation   = EHookAllocationOp::Unknown;
    std::uintptr_t       Address     = 0;
    size_t               Size        = 0;
    size_t               Alignment   = 0;
    uint64_t             TimestampNs = 0;
    std::uint32_t        ThreadId    = 0;
    IssueString          Message;
    MemoryPayloadPreview Payload;
};

struct LiveAllocationRecord {
    EHookAllocationOp     Operation       = EHookAllocationOp::Unknown;
    std::uintptr_t       Address         = 0;
    size_t               Size            = 0;
    size_t               Alignment       = 0;
    uint64_t             AllocationId    = 0;
    uint64_t             TimestampNs     = 0;
    std::uint32_t        ThreadId        = 0;
    std::uint32_t        FrameIndex      = 0;
    std::uint32_t        ResourceId      = 0;
    bool                 FromEngineEvent = false;
    bool                 FromThreadCache = false;
    bool                 FromCentralPool = false;
    bool                 FromOS          = false;
    MemoryPayloadPreview LastPayload;
};

struct MemoryTrackerStatistics {
    uint64_t EngineEventCount = 0;
    uint64_t HookEventCount   = 0;

    // P3: 任一 shard 的存活映射已降级为 count-only(只计数不保留逐块明细).
    bool CountOnlyActiveAllocations = false;

    uint64_t AllocateCount        = 0;
    uint64_t DeallocateCount      = 0;
    uint64_t ThreadCacheHitCount  = 0;
    uint64_t ThreadCacheMissCount = 0;
    uint64_t CentralFetchCount    = 0;
    uint64_t CentralReturnCount   = 0;
    uint64_t OsAllocateCount      = 0;
    uint64_t OsReleaseCount       = 0;
    uint64_t GuardCorruptionCount = 0;
    uint64_t UseAfterFreeCount    = 0;
    uint64_t ValidationErrorCount = 0;
    uint64_t HeapCorruptionCount  = 0;

    uint64_t HookAllocationCount        = 0;
    uint64_t HookFreeCount              = 0;
    uint64_t HookReallocCount           = 0;
    uint64_t HookNullFreeCount          = 0;
    uint64_t HookAllocationFailureCount = 0;

    uint64_t HookNewCount           = 0;
    uint64_t HookDeleteCount        = 0;
    uint64_t HookNewArrayCount      = 0;
    uint64_t HookDeleteArrayCount   = 0;
    uint64_t HookMallocCount        = 0;
    uint64_t HookFreeFunctionCount  = 0;
    uint64_t HookCallocCount        = 0;
    uint64_t HookAlignedNewCount    = 0;
    uint64_t HookAlignedDeleteCount = 0;

    uint64_t DoubleAllocationCount       = 0;
    uint64_t DoubleFreeCount             = 0;
    uint64_t InvalidFreeCount            = 0;
    uint64_t MismatchedFreeFunctionCount = 0;
    uint64_t SizeMismatchCount           = 0;
    uint64_t AlignmentMismatchCount      = 0;
    uint64_t IssueCount                  = 0;

    size_t TotalAllocatedBytes = 0;
    size_t TotalFreedBytes     = 0;
    size_t CurrentLiveBytes    = 0;
    size_t PeakLiveBytes       = 0;
    size_t CurrentLiveBlocks   = 0;
    size_t PeakLiveBlocks      = 0;
};

struct MemoryTrackerReport {
    MemoryTrackerStatistics           Statistics;
    std::vector<TraceRecord>          Timeline;
    std::vector<MemoryIssueRecord>    Issues;
    std::vector<LiveAllocationRecord> LiveAllocations;
    // P5: 元数据预算快照(与游戏内存分账; 报告生成时刻读取).
    impl::MetadataBudgetStats          MetadataBudget{};
};

class IMemoryTrackerReportBackend {
public:
    virtual ~IMemoryTrackerReportBackend() = default;

    [[nodiscard]] virtual bool write(
        const MemoryTrackerReport &  Report,
        const std::filesystem::path &Path) const = 0;
};

class JsonMemoryTrackerReportBackend final : public IMemoryTrackerReportBackend {
public:
    [[nodiscard]] bool write(
        const MemoryTrackerReport &  Report,
        const std::filesystem::path &Path) const override {
        std::ofstream Output(Path, std::ios::binary | std::ios::trunc);
        if (!Output.is_open()) {
            return false;
        }

        // @brief 全部字段经 FileWriter 抽象序列化(JsonWriter 实现), 内存中一次成型
        //        再单次写入文件: 消除逐段拼接、手动逗号管理与本地转义副本。
        infra::JsonWriter Writer(true, 2);
        Writer.beginObject();

        Writer.writeKey("statistics");
        writeStatistics(Report.Statistics, Writer);

        Writer.writeKey("metadataBudget");
        writeMetadataBudget(Report.MetadataBudget, Writer);

        Writer.writeKey("issues");
        writeIssues(Report.Issues, Writer);

        Writer.writeKey("liveAllocations");
        writeLiveAllocations(Report.LiveAllocations, Writer);

        Writer.writeKey("timeline");
        writeTimeline(Report.Timeline, Writer);

        Writer.endObject();

        const std::string Text = Writer.toString();
        Output.write(Text.data(), static_cast<std::streamsize>(Text.size()));
        Output << '\n';
        return Output.good();
    }

private:
    [[nodiscard]] static std::string pointerToString(const std::uintptr_t Address) {
        std::ostringstream Stream;
        Stream << "0x" << std::hex << std::uppercase << Address;
        return Stream.str();
    }

    [[nodiscard]] static const char *issueTypeName(const EMemoryIssueType Type) {
        switch (Type) {
            case EMemoryIssueType::DoubleAllocation:
                return "double_allocation";
            case EMemoryIssueType::DoubleFree:
                return "double_free";
            case EMemoryIssueType::InvalidFree:
                return "invalid_free";
            case EMemoryIssueType::MismatchedFreeFunction:
                return "mismatched_free_function";
            case EMemoryIssueType::SizeMismatch:
                return "size_mismatch";
            case EMemoryIssueType::AlignmentMismatch:
                return "alignment_mismatch";
            case EMemoryIssueType::GuardCorruption:
                return "guard_corruption";
            case EMemoryIssueType::UseAfterFree:
                return "use_after_free";
            case EMemoryIssueType::ValidationError:
                return "validation_error";
            case EMemoryIssueType::HeapCorruption:
                return "heap_corruption";
            case EMemoryIssueType::AllocationFailure:
                return "allocation_failure";
            case EMemoryIssueType::ReallocFailure:
                return "realloc_failure";
            default:
                return "unknown";
        }
    }

    static void writeStatistics(const MemoryTrackerStatistics &Stats, IFileWriter &Writer) {
        Writer.beginObject();
        Writer.writeKey("engineEventCount");
        Writer.writeUInt(Stats.EngineEventCount);
        Writer.writeKey("hookEventCount");
        Writer.writeUInt(Stats.HookEventCount);
        Writer.writeKey("countOnlyActiveAllocations");
        Writer.writeBool(Stats.CountOnlyActiveAllocations);
        Writer.writeKey("allocateCount");
        Writer.writeUInt(Stats.AllocateCount);
        Writer.writeKey("deallocateCount");
        Writer.writeUInt(Stats.DeallocateCount);
        Writer.writeKey("threadCacheHitCount");
        Writer.writeUInt(Stats.ThreadCacheHitCount);
        Writer.writeKey("threadCacheMissCount");
        Writer.writeUInt(Stats.ThreadCacheMissCount);
        Writer.writeKey("centralFetchCount");
        Writer.writeUInt(Stats.CentralFetchCount);
        Writer.writeKey("centralReturnCount");
        Writer.writeUInt(Stats.CentralReturnCount);
        Writer.writeKey("osAllocateCount");
        Writer.writeUInt(Stats.OsAllocateCount);
        Writer.writeKey("osReleaseCount");
        Writer.writeUInt(Stats.OsReleaseCount);
        Writer.writeKey("guardCorruptionCount");
        Writer.writeUInt(Stats.GuardCorruptionCount);
        Writer.writeKey("useAfterFreeCount");
        Writer.writeUInt(Stats.UseAfterFreeCount);
        Writer.writeKey("validationErrorCount");
        Writer.writeUInt(Stats.ValidationErrorCount);
        Writer.writeKey("heapCorruptionCount");
        Writer.writeUInt(Stats.HeapCorruptionCount);
        Writer.writeKey("hookAllocationCount");
        Writer.writeUInt(Stats.HookAllocationCount);
        Writer.writeKey("hookFreeCount");
        Writer.writeUInt(Stats.HookFreeCount);
        Writer.writeKey("hookReallocCount");
        Writer.writeUInt(Stats.HookReallocCount);
        Writer.writeKey("hookNullFreeCount");
        Writer.writeUInt(Stats.HookNullFreeCount);
        Writer.writeKey("hookAllocationFailureCount");
        Writer.writeUInt(Stats.HookAllocationFailureCount);
        Writer.writeKey("hookNewCount");
        Writer.writeUInt(Stats.HookNewCount);
        Writer.writeKey("hookDeleteCount");
        Writer.writeUInt(Stats.HookDeleteCount);
        Writer.writeKey("hookNewArrayCount");
        Writer.writeUInt(Stats.HookNewArrayCount);
        Writer.writeKey("hookDeleteArrayCount");
        Writer.writeUInt(Stats.HookDeleteArrayCount);
        Writer.writeKey("hookMallocCount");
        Writer.writeUInt(Stats.HookMallocCount);
        Writer.writeKey("hookFreeFunctionCount");
        Writer.writeUInt(Stats.HookFreeFunctionCount);
        Writer.writeKey("hookCallocCount");
        Writer.writeUInt(Stats.HookCallocCount);
        Writer.writeKey("hookAlignedNewCount");
        Writer.writeUInt(Stats.HookAlignedNewCount);
        Writer.writeKey("hookAlignedDeleteCount");
        Writer.writeUInt(Stats.HookAlignedDeleteCount);
        Writer.writeKey("doubleAllocationCount");
        Writer.writeUInt(Stats.DoubleAllocationCount);
        Writer.writeKey("doubleFreeCount");
        Writer.writeUInt(Stats.DoubleFreeCount);
        Writer.writeKey("invalidFreeCount");
        Writer.writeUInt(Stats.InvalidFreeCount);
        Writer.writeKey("mismatchedFreeFunctionCount");
        Writer.writeUInt(Stats.MismatchedFreeFunctionCount);
        Writer.writeKey("sizeMismatchCount");
        Writer.writeUInt(Stats.SizeMismatchCount);
        Writer.writeKey("alignmentMismatchCount");
        Writer.writeUInt(Stats.AlignmentMismatchCount);
        Writer.writeKey("issueCount");
        Writer.writeUInt(Stats.IssueCount);
        Writer.writeKey("totalAllocatedBytes");
        Writer.writeUInt(Stats.TotalAllocatedBytes);
        Writer.writeKey("totalFreedBytes");
        Writer.writeUInt(Stats.TotalFreedBytes);
        Writer.writeKey("currentLiveBytes");
        Writer.writeUInt(Stats.CurrentLiveBytes);
        Writer.writeKey("peakLiveBytes");
        Writer.writeUInt(Stats.PeakLiveBytes);
        Writer.writeKey("currentLiveBlocks");
        Writer.writeUInt(Stats.CurrentLiveBlocks);
        Writer.writeKey("peakLiveBlocks");
        Writer.writeUInt(Stats.PeakLiveBlocks);
        Writer.endObject();
    }

    static void writeMetadataBudget(const impl::MetadataBudgetStats &Stats, IFileWriter &Writer) {
        Writer.beginObject();
        Writer.writeKey("totalUsed");
        Writer.writeUInt(Stats.TotalUsed);
        Writer.writeKey("totalPeak");
        Writer.writeUInt(Stats.TotalPeak);
        Writer.writeKey("totalLimit");
        Writer.writeUInt(Stats.TotalLimit);
        Writer.writeKey("chunkCount");
        Writer.writeUInt(Stats.ChunkCount);
        Writer.writeKey("bulkChunkCount");
        Writer.writeUInt(Stats.BulkChunkCount);
        Writer.writeKey("rejectedCount");
        Writer.writeUInt(Stats.RejectedCount);
        Writer.writeKey("budgetEnforced");
        Writer.writeBool(Stats.BudgetEnforced);
        Writer.writeKey("mode");
        Writer.writeString(Stats.Mode == impl::EMetadataBudgetMode::Enforced ? "enforced" : "accounting_only");
        Writer.endObject();
    }

    static void writeIssues(const std::vector<MemoryIssueRecord> &Issues, IFileWriter &Writer) {
        Writer.beginArray();
        for (const MemoryIssueRecord &Issue: Issues) {
            Writer.beginObject();
            Writer.writeKey("type");
            Writer.writeString(issueTypeName(Issue.Type));
            Writer.writeKey("operation");
            Writer.writeString(hookOpName(Issue.Operation));
            Writer.writeKey("address");
            Writer.writeString(pointerToString(Issue.Address));
            Writer.writeKey("size");
            Writer.writeUInt(Issue.Size);
            Writer.writeKey("alignment");
            Writer.writeUInt(Issue.Alignment);
            Writer.writeKey("timestampNs");
            Writer.writeUInt(Issue.TimestampNs);
            Writer.writeKey("threadId");
            Writer.writeUInt(Issue.ThreadId);
            Writer.writeKey("message");
            Writer.writeString(Issue.Message);
            Writer.writeKey("payload");
            Writer.beginObject();
            Writer.writeKey("capturedBytes");
            Writer.writeUInt(Issue.Payload.CapturedBytes);
            Writer.writeKey("originalBytes");
            Writer.writeUInt(Issue.Payload.OriginalBytes);
            Writer.writeKey("hex");
            Writer.writeString(Issue.Payload.Hex);
            Writer.endObject();
            Writer.endObject();
        }
        Writer.endArray();
    }

    static void writeLiveAllocations(
        const std::vector<LiveAllocationRecord> &LiveAllocations,
        IFileWriter &                             Writer) {
        Writer.beginArray();
        for (const LiveAllocationRecord &Record: LiveAllocations) {
            Writer.beginObject();
            Writer.writeKey("operation");
            Writer.writeString(hookOpName(Record.Operation));
            Writer.writeKey("address");
            Writer.writeString(pointerToString(Record.Address));
            Writer.writeKey("size");
            Writer.writeUInt(Record.Size);
            Writer.writeKey("alignment");
            Writer.writeUInt(Record.Alignment);
            Writer.writeKey("allocationId");
            Writer.writeUInt(Record.AllocationId);
            Writer.writeKey("timestampNs");
            Writer.writeUInt(Record.TimestampNs);
            Writer.writeKey("threadId");
            Writer.writeUInt(Record.ThreadId);
            Writer.writeKey("frameIndex");
            Writer.writeUInt(Record.FrameIndex);
            Writer.writeKey("resourceId");
            Writer.writeUInt(Record.ResourceId);
            Writer.writeKey("fromEngineEvent");
            Writer.writeBool(Record.FromEngineEvent);
            Writer.writeKey("fromThreadCache");
            Writer.writeBool(Record.FromThreadCache);
            Writer.writeKey("fromCentralPool");
            Writer.writeBool(Record.FromCentralPool);
            Writer.writeKey("fromOS");
            Writer.writeBool(Record.FromOS);
            Writer.writeKey("payload");
            Writer.beginObject();
            Writer.writeKey("capturedBytes");
            Writer.writeUInt(Record.LastPayload.CapturedBytes);
            Writer.writeKey("originalBytes");
            Writer.writeUInt(Record.LastPayload.OriginalBytes);
            Writer.writeKey("hex");
            Writer.writeString(Record.LastPayload.Hex);
            Writer.endObject();
            Writer.endObject();
        }
        Writer.endArray();
    }

    static void writeTimeline(const std::vector<TraceRecord> &Timeline, IFileWriter &Writer) {
        Writer.beginArray();
        for (const TraceRecord &Record: Timeline) {
            Writer.beginObject();
            Writer.writeKey("name");
            Writer.writeString(Record.Name);
            Writer.writeKey("source");
            Writer.writeString(Record.Source);
            Writer.writeKey("timestampUs");
            Writer.writeUInt(Record.TimestampUs);
            Writer.writeKey("threadId");
            Writer.writeUInt(Record.ThreadId);
            Writer.writeKey("address");
            Writer.writeString(pointerToString(Record.Address));
            Writer.writeKey("size");
            Writer.writeUInt(Record.Size);
            Writer.writeKey("alignment");
            Writer.writeUInt(Record.Alignment);
            Writer.writeKey("allocationId");
            Writer.writeUInt(Record.AllocationId);
            Writer.writeKey("resourceId");
            Writer.writeUInt(Record.ResourceId);
            Writer.endObject();
        }
        Writer.endArray();
    }
};

/**
 * @brief 全局内存跟踪器: 时间线/统计/问题/存活分配.
 * @note 2026-11-30 起按指针哈希分片(16 分片): 每分片独立 mutex + 映射 +
 *       统计 + 时间线, 热路径只锁单个分片, 消除 debug 构建下多线程分配的
 *       全局串行化. 报告读取时按分片聚合.
 */
class MemoryTracker {
public:
    [[nodiscard]] static constexpr bool isCompiledEnabled() noexcept {
        return MemoryCompileEnableDebugGuards;
    }

    /**
     * @brief 将内存事件转换为跟踪器记录与统计信息.
     * @param
     *     - Event  const MemoryEvent&  分配器管线发出的事件.
     * @usage
     *     - 将一个跟踪器实例绑定到 AllocatorFacade 事件总线.
     * @note 跟踪器自身在做记录/聚合期间(HookSuppressionScope 生效区间)
     *       发生的嵌套分配事件被跳过: 全局 new 被替换后, 跟踪器内部容器
     *       的分配会重入事件总线, 若不抑制将在持有分片互斥的情况下再次
     *       尝试锁定分片造成自死锁.
     * @return
     *     - void
     */
    void onMemoryEvent(const MemoryEvent &Event) {
        if constexpr (isCompiledEnabled()) {
            if (isTrackingSuppressedForCurrentThread()) {
                return; // 跟踪器内部分配的自递归防护
            }
            global().recordEngineEvent(Event);
        }
    }

    /**
     * @brief 通知跟踪器由 hook 包装捕获到的一次分配.
     * @param
     *     - Operation  HookAllocationOp  Hook 操作类型.
     *     - Ptr        void*             返回的分配指针.
     *     - Size       size_t       请求的大小.
     *     - Alignment  size_t       请求的对齐值或未知标记.
     *     - Caller     void*             调用方返回地址(如果可用).
     * @usage
     *     - 由 new/malloc hook 包装调用.
     * @return
     *     - void
     */
    static void onHookAllocation(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        if constexpr (!isCompiledEnabled()) {
            (void) Operation;
            (void) Ptr;
            (void) Size;
            (void) Alignment;
            (void) Caller;
            return;
        }

        global().recordHookAllocation(Operation, Ptr, Size, Alignment, Caller);
    }

    /**
     * @brief 通知跟踪器由 hook 包装捕获到的一次释放.
     * @param
     *     - Operation  HookAllocationOp  Hook 操作类型.
     *     - Ptr        void*             传给 free/delete 的指针.
     *     - Size       size_t       可选的大小(或未知标记).
     *     - Alignment  size_t       可选的对齐值(或未知标记).
     *     - Caller     void*             调用方返回地址(如果可用).
     * @usage
     *     - 在真正 free 之前由 new/malloc hook 包装调用.
     * @return
     *     - void
     */
    static void onHookFree(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        if constexpr (!isCompiledEnabled()) {
            (void) Operation;
            (void) Ptr;
            (void) Size;
            (void) Alignment;
            (void) Caller;
            return;
        }

        global().recordHookFree(Operation, Ptr, Size, Alignment, Caller);
    }

    /**
     * @brief 通知跟踪器由 hook 包装捕获的 realloc 行为.
     * @param
     *     - OldPtr     void*        传给 realloc 的旧指针.
     *     - NewPtr     void*        realloc 返回的指针.
     *     - NewSize    size_t  请求的新大小.
     *     - Caller     void*        调用方返回地址(如果可用).
     * @usage
     *     - 在真正的 realloc 返回后由 realloc hook 包装调用.
     * @return
     *     - void
     */
    static void onHookReallocate(
        void*        OldPtr,
        void*        NewPtr,
        const size_t NewSize,
        void*        Caller) {
        if constexpr (!isCompiledEnabled()) {
            (void) OldPtr;
            (void) NewPtr;
            (void) NewSize;
            (void) Caller;
            return;
        }

        global().recordHookReallocate(OldPtr, NewPtr, NewSize, Caller);
    }

    /**
     * @brief 通知跟踪器由 hook 包装捕获到的分配失败.
     * @param
     *     - Operation  HookAllocationOp  Hook 操作类型.
     *     - Size       size_t       请求的大小.
     *     - Alignment  size_t       请求的对齐值或未知标记.
     *     - Caller     void*             调用方返回地址(如果可用).
     * @usage
     *     - 当 hook 包装从分配器函数收到 null 时调用.
     * @return
     *     - void
     */
    static void onHookAllocationFailure(
        const EHookAllocationOp Operation,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        if constexpr (!isCompiledEnabled()) {
            (void) Operation;
            (void) Size;
            (void) Alignment;
            (void) Caller;
            return;
        }

        global().recordHookAllocationFailure(Operation, Size, Alignment, Caller);
    }

    [[nodiscard]] static MemoryTracker &global() {
        struct StorageBlock {
            alignas(MemoryTracker) std::byte Data[sizeof(MemoryTracker)];
        };

        static StorageBlock   Storage;
        static MemoryTracker* Instance = []() -> MemoryTracker * {
            struct BootstrapSuppressionScope {
                EventEmitScope Events;
                BootstrapSuppressionScope() {
                    ++getHookSuppressionDepth();
                }

                ~BootstrapSuppressionScope() {
                    --getHookSuppressionDepth();
                }
            } Scope;

            (void) Scope;
            return new(Storage.Data) MemoryTracker();
        }();
        return *Instance;
    }

    static void setHookEnabled(const bool Enabled) {
        if constexpr (!isCompiledEnabled()) {
            global().HookEnabled.store(false, std::memory_order_release);
            (void) Enabled;
            return;
        }

        global().HookEnabled.store(Enabled, std::memory_order_release);
    }

    [[nodiscard]] static bool isHookEnabled() {
        if constexpr (!isCompiledEnabled()) {
            return false;
        }

        return global().HookEnabled.load(std::memory_order_acquire);
    }

    [[nodiscard]] static bool isTrackingSuppressedForCurrentThread() noexcept {
        return getHookSuppressionDepth() > 0;
    }

    static void setPayloadPreviewBytes(const size_t Bytes) {
        global().PayloadPreviewBytes.store(Bytes, std::memory_order_relaxed);
    }

    [[nodiscard]] static size_t getPayloadPreviewBytes() {
        return global().PayloadPreviewBytes.load(std::memory_order_relaxed);
    }

    static void setFreedHistoryLimit(const size_t Limit) {
        // 分片化后历史上限是全局软限制: 写入原子, 各分片在自身下一次
        // rememberFreedAllocationLocked 时执行裁剪.
        global().FreedHistoryLimit.store(std::max<size_t>(1, Limit), std::memory_order_relaxed);
    }

    [[nodiscard]] static size_t getFreedHistoryLimit() {
        return global().FreedHistoryLimit.load(std::memory_order_relaxed);
    }

    /**
     * @brief P3: 存活映射软限(字节). 超出后该分片降级为 count-only.
     * @param Limit size_t 软限字节; 0 = 永不降级.
     */
    static void setActiveAllocationSoftLimitBytes(const size_t Limit) {
        global().ActiveAllocationSoftLimitBytes.store(Limit, std::memory_order_relaxed);
    }

    [[nodiscard]] static size_t getActiveAllocationSoftLimitBytes() {
        return global().ActiveAllocationSoftLimitBytes.load(std::memory_order_relaxed);
    }

    /** @brief P3: 每分片问题记录上限(超限丢最旧). 0 = 不限制. */
    static void setIssuesSoftLimit(const size_t Limit) {
        global().IssuesSoftLimit.store(Limit, std::memory_order_relaxed);
    }

    [[nodiscard]] static size_t getIssuesSoftLimit() {
        return global().IssuesSoftLimit.load(std::memory_order_relaxed);
    }

    static void setMaxTimelineEntries(const size_t Limit) {
        global().MaxTimelineEntries.store(Limit, std::memory_order_relaxed);
    }

    [[nodiscard]] static size_t getMaxTimelineEntries() {
        return global().MaxTimelineEntries.load(std::memory_order_relaxed);
    }

    /**
     * @brief 使用 JSON 后端冲刷完整的跟踪器报告.
     * @param
     *     - InPath  const std::filesystem::path&  输出路径.
     * @usage
     *     - 当测试/运行后需要持久化报告文件时使用.
     * @return
     *     - bool  报告成功写入时为 true.
     */
    [[nodiscard]] bool flushToFile(const std::filesystem::path &InPath) const {
        JsonMemoryTrackerReportBackend Backend;
        return flushReport(InPath, Backend);
    }

    /**
     * @brief 通过自定义报告后端冲刷跟踪器报告.
     * @param
     *     - InPath    const std::filesystem::path&       输出路径.
     *     - Backend   const IMemoryTrackerReportBackend&  后端实现.
     * @usage
     *     - 用于扩展报告格式(json/yml 等), 同时共享 infra 快照.
     * @return
     *     - bool  后端成功写入报告时为 true.
     */
    [[nodiscard]] bool flushReport(
        const std::filesystem::path &      InPath,
        const IMemoryTrackerReportBackend &Backend) const {
        return Backend.write(getReport(), InPath);
    }

    /**
     * @brief 获取不可变的报告快照.
     * @param
     *     - none
     * @usage
     *     - 在内存中读取详细的统计信息、问题与存活分配.
     * @return
     *     - MemoryTrackerReport  快照副本.
     */
    [[nodiscard]] MemoryTrackerReport getReport() const {
        HookSuppressionScope Scope;
        MemoryTrackerReport  Report;
        Report.Statistics   = getStatisticsImpl();
        Report.MetadataBudget = impl::MetadataBudget::self().getStats();

        std::vector<TraceRecord> Timeline;
        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            Timeline.insert(Timeline.end(), Shard.Timeline.begin(), Shard.Timeline.end());
        }
        std::stable_sort(
                         Timeline.begin(),
                         Timeline.end(),
                         [](const TraceRecord &Left, const TraceRecord &Right) {
                             return Left.TimestampUs < Right.TimestampUs;
                         });
        Report.Timeline = std::move(Timeline);

        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            Report.Issues.insert(Report.Issues.end(), Shard.Issues.begin(), Shard.Issues.end());
        }
        std::stable_sort(
                         Report.Issues.begin(),
                         Report.Issues.end(),
                         [](const MemoryIssueRecord &Left, const MemoryIssueRecord &Right) {
                             return Left.TimestampNs < Right.TimestampNs;
                         });

        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            for (const auto &[Ptr, Allocation]: Shard.ActiveAllocations) {
                LiveAllocationRecord Record;
                Record.Operation       = Allocation.Operation;
                Record.Address         = reinterpret_cast<std::uintptr_t>(Ptr);
                Record.Size            = Allocation.Size;
                Record.Alignment       = Allocation.Alignment;
                Record.AllocationId    = Allocation.AllocationId;
                Record.TimestampNs     = Allocation.TimestampNs;
                Record.ThreadId        = Allocation.ThreadId;
                Record.FrameIndex      = Allocation.FrameIndex;
                Record.ResourceId      = Allocation.ResourceId;
                Record.FromEngineEvent = Allocation.FromEngineEvent;
                Record.FromThreadCache = Allocation.FromThreadCache;
                Record.FromCentralPool = Allocation.FromCentralPool;
                Record.FromOS          = Allocation.FromOS;
                Record.LastPayload     = Allocation.LastPayload;
                Report.LiveAllocations.push_back(std::move(Record));
            }
        }

        return Report;
    }

    [[nodiscard]] MemoryTrackerStatistics getStatistics() const {
        HookSuppressionScope Scope;
        return getStatisticsImpl();
    }

    /**
     * @brief 查询当前缓冲的事件数量.
     * @param
     *     - none
     * @usage
     *     - 与检查跟踪器活动的现有测试保持兼容.
     * @return
     *     - size_t  时间线记录的数量.
     */
    [[nodiscard]] size_t getEventCount() const {
        HookSuppressionScope Scope;
        size_t               Count = 0;
        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            Count += Shard.Timeline.size();
        }
        return Count;
    }

    void clear() {
        HookSuppressionScope Scope;
        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            Shard.Timeline.clear();
            Shard.Issues.clear();
            Shard.ActiveAllocations.clear();
            Shard.FreedAllocations.clear();
            Shard.FreedOrder.clear();
            Shard.Statistics        = {};
            Shard.NextFreedSequence = 0;
            Shard.CountOnlyActiveAllocations.store(false, std::memory_order_relaxed);
        }
    }

private:
    static constexpr size_t ShardCount = 16;

    struct ActiveAllocation {
        EHookAllocationOp     Operation       = EHookAllocationOp::Unknown;
        size_t               Size            = 0;
        size_t               Alignment       = MemoryTrackerUnknownSize;
        uint64_t             AllocationId    = 0;
        uint64_t             TimestampNs     = 0;
        std::uint32_t        ThreadId        = 0;
        std::uint32_t        FrameIndex      = 0;
        std::uint32_t        ResourceId      = 0;
        bool                 FromEngineEvent = false;
        bool                 FromThreadCache = false;
        bool                 FromCentralPool = false;
        bool                 FromOS          = false;
        MemoryPayloadPreview LastPayload;
    };

    struct FreedAllocation {
        uint64_t             Sequence        = 0;
        EHookAllocationOp     FreedBy         = EHookAllocationOp::Unknown;
        size_t               Size            = 0;
        size_t               Alignment       = MemoryTrackerUnknownSize;
        uint64_t             TimestampNs     = 0;
        std::uint32_t        ThreadId        = 0;
        bool                 FromEngineEvent = false;
        MemoryPayloadPreview Payload;
    };

    struct FreedOrderEntry {
        void*    Ptr      = nullptr;
        uint64_t Sequence = 0;
    };

    struct TrackerShard {
        std::mutex                           Mutex;
        // P2: 全部容器经 ObserverAllocator(监控隔离); P3: CountOnly 降级标志.
        std::unordered_map<
            void *, ActiveAllocation,
            std::hash<void *>, std::equal_to<void *>,
            ObserverAllocator<std::pair<void *const, ActiveAllocation>, impl::EMetadataCategory::TrackerActive>> ActiveAllocations;
        std::unordered_map<
            void *, FreedAllocation,
            std::hash<void *>, std::equal_to<void *>,
            ObserverAllocator<std::pair<void *const, FreedAllocation>, impl::EMetadataCategory::TrackerFreed>> FreedAllocations;
        std::deque<FreedOrderEntry, ObserverAllocator<FreedOrderEntry, impl::EMetadataCategory::TrackerFreed>> FreedOrder;
        std::deque<TraceRecord, ObserverAllocator<TraceRecord, impl::EMetadataCategory::TrackerTimeline>> Timeline;
        std::vector<MemoryIssueRecord, ObserverAllocator<MemoryIssueRecord, impl::EMetadataCategory::TrackerIssues>> Issues;
        MemoryTrackerStatistics                      Statistics;
        uint64_t                                     NextFreedSequence = 0;
        // P3: 存活映射超软限后降级为只计数(统计口径继续精确, 逐块明细放弃).
        std::atomic<bool>                            CountOnlyActiveAllocations{false};
    };

    [[nodiscard]] static int& getHookSuppressionDepth() noexcept {
        static thread_local int Depth = 0;
        return Depth;
    }

    class HookSuppressionScope {
    public:
        HookSuppressionScope() {
            ++getHookSuppressionDepth();
        }

        ~HookSuppressionScope() {
            --getHookSuppressionDepth();
        }
    private:
        EventEmitScope Events;
    };

    MemoryTracker() = default;

    [[nodiscard]] static size_t shardIndexFor(const void* Ptr) noexcept {
        if (Ptr) {
            const uintptr_t Address = reinterpret_cast<uintptr_t>(Ptr);
            const size_t    Mixed   = static_cast<size_t>((Address >> 4) ^ (Address >> 16) ^ (Address >> 32));
            return Mixed % ShardCount;
        }

        thread_local const size_t ThreadHash =
            static_cast<size_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        return ThreadHash % ShardCount;
    }

    [[nodiscard]] static std::uint32_t threadIdFrom(const std::thread::id &Id) {
        return static_cast<std::uint32_t>(std::hash<std::thread::id>{}(Id));
    }

    [[nodiscard]] static std::uint32_t currentThreadId() {
        return threadIdFrom(std::this_thread::get_id());
    }

    [[nodiscard]] static EHookAllocationOp expectedFreeOperation(const EHookAllocationOp Operation) {
        switch (Operation) {
            case EHookAllocationOp::New:
                return EHookAllocationOp::Delete;
            case EHookAllocationOp::NewArray:
                return EHookAllocationOp::DeleteArray;
            case EHookAllocationOp::AlignedNew:
                return EHookAllocationOp::AlignedDelete;
            case EHookAllocationOp::Malloc:
            case EHookAllocationOp::Calloc:
            case EHookAllocationOp::Realloc:
                return EHookAllocationOp::Free;
            default:
                return EHookAllocationOp::Unknown;
        }
    }

    [[nodiscard]] static const char *eventTypeName(const MemoryEventType Type) {
        switch (Type) {
            case MemoryEventType::Allocate:
                return "Allocate";
            case MemoryEventType::Deallocate:
                return "Deallocate";
            case MemoryEventType::ThreadCacheHit:
                return "ThreadCacheHit";
            case MemoryEventType::ThreadCacheMiss:
                return "ThreadCacheMiss";
            case MemoryEventType::CentralFetch:
                return "CentralFetch";
            case MemoryEventType::CentralReturn:
                return "CentralReturn";
            case MemoryEventType::GuardCorruption:
                return "GuardCorruption";
            case MemoryEventType::UseAfterFree:
                return "UseAfterFree";
            case MemoryEventType::DoubleFree:
                return "DoubleFree";
            case MemoryEventType::ValidationError:
                return "ValidationError";
            case MemoryEventType::Reserve:
                return "Reserve";
            case MemoryEventType::Commit:
                return "Commit";
            case MemoryEventType::Decommit:
                return "Decommit";
            case MemoryEventType::Release:
                return "Release";
            case MemoryEventType::PageAllocate:
                return "PageAllocate";
            case MemoryEventType::PageFree:
                return "PageFree";
            case MemoryEventType::Reallocate:
                return "Reallocate";
            case MemoryEventType::HeapCorruption:
                return "HeapCorruption";
            default:
                return "Unknown";
        }
    }

    [[nodiscard]] MemoryTrackerStatistics getStatisticsImpl() const {
        MemoryTrackerStatistics Aggregated;
        for (TrackerShard &Shard: global().Shards) {
            std::lock_guard Lock(Shard.Mutex);
            aggregateStatisticsInto(Aggregated, Shard.Statistics);
            if (Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
                Aggregated.CountOnlyActiveAllocations = true;
            }
        }
        return Aggregated;
    }

    static void aggregateStatisticsInto(MemoryTrackerStatistics &Dst, const MemoryTrackerStatistics &Src) noexcept {
        Dst.EngineEventCount += Src.EngineEventCount;
        Dst.HookEventCount   += Src.HookEventCount;

        Dst.AllocateCount        += Src.AllocateCount;
        Dst.DeallocateCount      += Src.DeallocateCount;
        Dst.ThreadCacheHitCount  += Src.ThreadCacheHitCount;
        Dst.ThreadCacheMissCount += Src.ThreadCacheMissCount;
        Dst.CentralFetchCount    += Src.CentralFetchCount;
        Dst.CentralReturnCount   += Src.CentralReturnCount;
        Dst.OsAllocateCount      += Src.OsAllocateCount;
        Dst.OsReleaseCount       += Src.OsReleaseCount;
        Dst.GuardCorruptionCount += Src.GuardCorruptionCount;
        Dst.UseAfterFreeCount    += Src.UseAfterFreeCount;
        Dst.ValidationErrorCount += Src.ValidationErrorCount;
        Dst.HeapCorruptionCount  += Src.HeapCorruptionCount;

        Dst.HookAllocationCount        += Src.HookAllocationCount;
        Dst.HookFreeCount              += Src.HookFreeCount;
        Dst.HookReallocCount           += Src.HookReallocCount;
        Dst.HookNullFreeCount          += Src.HookNullFreeCount;
        Dst.HookAllocationFailureCount += Src.HookAllocationFailureCount;

        Dst.HookNewCount           += Src.HookNewCount;
        Dst.HookDeleteCount        += Src.HookDeleteCount;
        Dst.HookNewArrayCount      += Src.HookNewArrayCount;
        Dst.HookDeleteArrayCount   += Src.HookDeleteArrayCount;
        Dst.HookMallocCount        += Src.HookMallocCount;
        Dst.HookFreeFunctionCount  += Src.HookFreeFunctionCount;
        Dst.HookCallocCount        += Src.HookCallocCount;
        Dst.HookAlignedNewCount    += Src.HookAlignedNewCount;
        Dst.HookAlignedDeleteCount += Src.HookAlignedDeleteCount;

        Dst.DoubleAllocationCount       += Src.DoubleAllocationCount;
        Dst.DoubleFreeCount             += Src.DoubleFreeCount;
        Dst.InvalidFreeCount            += Src.InvalidFreeCount;
        Dst.MismatchedFreeFunctionCount += Src.MismatchedFreeFunctionCount;
        Dst.SizeMismatchCount           += Src.SizeMismatchCount;
        Dst.AlignmentMismatchCount      += Src.AlignmentMismatchCount;
        Dst.IssueCount                  += Src.IssueCount;

        Dst.TotalAllocatedBytes += Src.TotalAllocatedBytes;
        Dst.TotalFreedBytes     += Src.TotalFreedBytes;
        Dst.CurrentLiveBytes    += Src.CurrentLiveBytes;
        Dst.PeakLiveBytes       = std::max(Dst.PeakLiveBytes, Src.PeakLiveBytes);
        Dst.CurrentLiveBlocks   += Src.CurrentLiveBlocks;
        Dst.PeakLiveBlocks      = std::max(Dst.PeakLiveBlocks, Src.PeakLiveBlocks);
    }

    [[nodiscard]] MemoryPayloadPreview capturePayloadPreview(const void* Ptr, const size_t Size) const {
        MemoryPayloadPreview Preview;
        Preview.OriginalBytes = Size;

        if constexpr (!MemoryCompileEnableDebugGuards) {
            return Preview;
        }

        const size_t PreviewBytes = PayloadPreviewBytes.load(std::memory_order_relaxed);
        if (!Ptr || Size == 0 || PreviewBytes == 0) {
            return Preview;
        }

        const size_t CaptureBytes = std::min(Size, PreviewBytes);
        Preview.CapturedBytes     = CaptureBytes;
        const auto* Bytes         = static_cast<const uint8_t *>(Ptr);

        std::ostringstream Stream;
        Stream << std::hex << std::setfill('0');
        for (size_t Index = 0; Index < CaptureBytes; ++Index) {
            Stream << std::setw(2) << static_cast<unsigned>(Bytes[Index]);
            if (Index + 1 < CaptureBytes) {
                Stream << ' ';
            }
        }

        Preview.Hex = Stream.str();
        return Preview;
    }

    void appendTimelineLocked(
        TrackerShard &       Shard,
        const std::string &  Name,
        const std::string &  Source,
        const uint64_t       TimestampNs,
        const std::uint32_t  ThreadId,
        const std::uintptr_t Address,
        const size_t         Size,
        const size_t         Alignment,
        const uint64_t       AllocationId,
        const std::uint32_t  ResourceId) {
        TraceRecord Record;
        Record.Name         = Name;
        Record.Source       = Source;
        Record.TimestampUs  = TimestampNs / 1000;
        Record.ThreadId     = ThreadId;
        Record.Address      = Address;
        Record.Size         = Size;
        Record.Alignment    = Alignment;
        Record.AllocationId = AllocationId;
        Record.ResourceId   = ResourceId;

        const size_t Limit = MaxTimelineEntries.load(std::memory_order_relaxed);
        if (Limit == 0) {
            return;
        }
        Shard.Timeline.push_back(std::move(Record));
        if (Shard.Timeline.size() > Limit) {
            Shard.Timeline.pop_front();
        }
    }

    void addIssueLocked(
        TrackerShard &             Shard,
        const EMemoryIssueType     Type,
        const EHookAllocationOp    Operation,
        const std::uintptr_t       Address,
        const size_t               Size,
        const size_t               Alignment,
        const std::string &        Message,
        const MemoryPayloadPreview &Payload,
        const uint64_t             TimestampNs,
        const std::uint32_t        ThreadId) {
        MemoryIssueRecord Issue;
        Issue.Type        = Type;
        Issue.Operation   = Operation;
        Issue.Address     = Address;
        Issue.Size        = Size;
        Issue.Alignment   = Alignment;
        Issue.TimestampNs = TimestampNs;
        Issue.ThreadId    = ThreadId;
        Issue.Message     = Message;
        Issue.Payload     = Payload;
        Shard.Issues.push_back(std::move(Issue));
        ++Shard.Statistics.IssueCount;

        // P3: 问题上限(超限丢最旧), 防止问题风暴吃光监控预算.
        const size_t Limit = global().IssuesSoftLimit.load(std::memory_order_relaxed);
        while (Limit != 0 && Shard.Issues.size() > Limit) {
            Shard.Issues.erase(Shard.Issues.begin());
        }
    }

    void rememberFreedAllocationLocked(TrackerShard &Shard, void* Ptr, const FreedAllocation &Record) {
        Shard.FreedAllocations[Ptr] = Record;
        Shard.FreedOrder.push_back(FreedOrderEntry{Ptr, Record.Sequence});
        trimFreedHistoryLocked(Shard);
    }

    void trimFreedHistoryLocked(TrackerShard &Shard) {
        const size_t Limit = FreedHistoryLimit.load(std::memory_order_relaxed);
        while (Shard.FreedOrder.size() > Limit) {
            const FreedOrderEntry Entry = Shard.FreedOrder.front();
            Shard.FreedOrder.pop_front();

            auto Iter = Shard.FreedAllocations.find(Entry.Ptr);
            if (Iter != Shard.FreedAllocations.end() && Iter->second.Sequence == Entry.Sequence) {
                Shard.FreedAllocations.erase(Iter);
            }
        }
    }

    void updateHookOperationCountersLocked(TrackerShard &Shard, const EHookAllocationOp Operation) {
        switch (Operation) {
            case EHookAllocationOp::New:
                ++Shard.Statistics.HookNewCount;
                break;
            case EHookAllocationOp::Delete:
                ++Shard.Statistics.HookDeleteCount;
                break;
            case EHookAllocationOp::NewArray:
                ++Shard.Statistics.HookNewArrayCount;
                break;
            case EHookAllocationOp::DeleteArray:
                ++Shard.Statistics.HookDeleteArrayCount;
                break;
            case EHookAllocationOp::Malloc:
                ++Shard.Statistics.HookMallocCount;
                break;
            case EHookAllocationOp::Free:
                ++Shard.Statistics.HookFreeFunctionCount;
                break;
            case EHookAllocationOp::Calloc:
                ++Shard.Statistics.HookCallocCount;
                break;
            case EHookAllocationOp::AlignedNew:
                ++Shard.Statistics.HookAlignedNewCount;
                break;
            case EHookAllocationOp::AlignedDelete:
                ++Shard.Statistics.HookAlignedDeleteCount;
                break;
            default:
                break;
        }
    }

    // P3: 存活映射超过软限(字节)时, 该分片降级为 count-only —— 丢弃逐块
    // 明细(统计计数由 Shard.Statistics 独立维护, 不受影响), 防止元数据
    // 吃掉游戏内存. 调用方须持有 Shard.Mutex.
    void maybeDowngradeToCountOnlyLocked(TrackerShard &Shard) {
        if (Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
            return;
        }
        const size_t SoftLimit = global().ActiveAllocationSoftLimitBytes.load(std::memory_order_relaxed);
        if (SoftLimit == 0) {
            return;
        }
        if (impl::MetadataBudget::self().getUsed(impl::EMetadataCategory::TrackerActive) <= SoftLimit) {
            return;
        }
        Shard.ActiveAllocations.clear();
        Shard.FreedAllocations.clear();
        Shard.FreedOrder.clear();
        Shard.CountOnlyActiveAllocations.store(true, std::memory_order_relaxed);
    }

    void recordEngineEvent(const MemoryEvent &Event) {
        // 守卫未启用时整个函数体被丢弃, 避免产生不可达代码告警.
        if constexpr (isCompiledEnabled()) {
            HookSuppressionScope Scope;
            TrackerShard &       Shard = Shards[shardIndexFor(Event.UserPtr)];
            std::lock_guard      Lock(Shard.Mutex);
            ++Shard.Statistics.EngineEventCount;

            appendTimelineLocked(
                                 Shard,
                                 eventTypeName(Event.Type),
                                 "engine",
                                 Event.Timestamp,
                                 threadIdFrom(Event.ThreadId),
                                 reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                 Event.Size,
                                 Event.Alignment,
                                 Event.AllocationId,
                                 Event.ResourceId);

            switch (Event.Type) {
                case MemoryEventType::Allocate: {
                    ++Shard.Statistics.AllocateCount;
                    Shard.Statistics.TotalAllocatedBytes += Event.Size;

                    if (Event.FromOS) {
                        ++Shard.Statistics.OsAllocateCount;
                    }

                    // L8 修复: 先判定"新分配 vs 原地重分配", 存活字节/块数只在新分配时
                    // 累加(原地重分配按新旧尺寸增量调整), 避免同一存活指针第二次 Allocate
                    // 造成 CurrentLiveBytes/CurrentLiveBlocks 重复计数.
                    bool   IsInPlace = false;
                    size_t OldSize   = 0;
                    if (Event.UserPtr && !Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
                        auto Existing = Shard.ActiveAllocations.find(Event.UserPtr);
                        if (Existing != Shard.ActiveAllocations.end() && Existing->second.FromEngineEvent) {
                            IsInPlace                    = true;
                            OldSize                      = Existing->second.Size;
                            Existing->second.Size            = Event.Size;
                            Existing->second.Alignment       = Event.Alignment;
                            Existing->second.AllocationId    = Event.AllocationId;
                            Existing->second.TimestampNs     = Event.Timestamp;
                            Existing->second.ThreadId        = threadIdFrom(Event.ThreadId);
                            Existing->second.FrameIndex      = Event.FrameIndex;
                            Existing->second.ResourceId      = Event.ResourceId;
                            Existing->second.FromThreadCache = Event.FromThreadCache;
                            Existing->second.FromCentralPool = Event.FromCentralPool;
                            Existing->second.FromOS          = Event.FromOS;
                            Shard.FreedAllocations.erase(Event.UserPtr);
                        }
                        else {
                            ActiveAllocation Allocation;
                            Allocation.Operation             = EHookAllocationOp::Unknown;
                            Allocation.Size                  = Event.Size;
                            Allocation.Alignment             = Event.Alignment;
                            Allocation.AllocationId          = Event.AllocationId;
                            Allocation.TimestampNs           = Event.Timestamp;
                            Allocation.ThreadId              = threadIdFrom(Event.ThreadId);
                            Allocation.FrameIndex            = Event.FrameIndex;
                            Allocation.ResourceId            = Event.ResourceId;
                            Allocation.FromEngineEvent       = true;
                            Allocation.FromThreadCache       = Event.FromThreadCache;
                            Allocation.FromCentralPool       = Event.FromCentralPool;
                            Allocation.FromOS                = Event.FromOS;
                            Shard.ActiveAllocations[Event.UserPtr] = std::move(Allocation);
                            Shard.FreedAllocations.erase(Event.UserPtr);
                            maybeDowngradeToCountOnlyLocked(Shard);
                        }
                    }

                    if (IsInPlace) {
                        Shard.Statistics.CurrentLiveBytes =
                            Shard.Statistics.CurrentLiveBytes >= OldSize
                                ? Shard.Statistics.CurrentLiveBytes - OldSize
                                : 0;
                        Shard.Statistics.CurrentLiveBytes += Event.Size;
                    }
                    else {
                        Shard.Statistics.CurrentLiveBytes += Event.Size;
                        ++Shard.Statistics.CurrentLiveBlocks;
                    }
                    updatePeak(Shard.Statistics.PeakLiveBytes, Shard.Statistics.CurrentLiveBytes);
                    updatePeak(Shard.Statistics.PeakLiveBlocks, Shard.Statistics.CurrentLiveBlocks);
                    break;
                }

                case MemoryEventType::Deallocate: {
                    size_t ReleasedSize = 0;
                    if (Event.UserPtr && !Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
                        auto ActiveIter = Shard.ActiveAllocations.find(Event.UserPtr);
                        if (ActiveIter != Shard.ActiveAllocations.end()) {
                            ReleasedSize = ActiveIter->second.Size;
                            if (Shard.Statistics.CurrentLiveBlocks > 0) --Shard.Statistics.CurrentLiveBlocks;

                            FreedAllocation Freed;
                            Freed.Sequence        = ++Shard.NextFreedSequence;
                            Freed.FreedBy         = EHookAllocationOp::Unknown;
                            Freed.Size            = ActiveIter->second.Size;
                            Freed.Alignment       = ActiveIter->second.Alignment;
                            Freed.TimestampNs     = Event.Timestamp;
                            Freed.ThreadId        = threadIdFrom(Event.ThreadId);
                            Freed.FromEngineEvent = true;
                            rememberFreedAllocationLocked(Shard, Event.UserPtr, Freed);
                            Shard.ActiveAllocations.erase(ActiveIter);
                        }
                        else {
                            Shard.FreedAllocations.erase(Event.UserPtr);
                        }
                    }
                    else if (Event.UserPtr) {
                        // P3 count-only: 引擎事件携带真实尺寸, 以事件尺寸扣减.
                        ReleasedSize = Event.Size;
                        if (Shard.Statistics.CurrentLiveBlocks > 0) --Shard.Statistics.CurrentLiveBlocks;
                    }

                    ++Shard.Statistics.DeallocateCount;
                    Shard.Statistics.TotalFreedBytes += ReleasedSize;
                    Shard.Statistics.CurrentLiveBytes = Shard.Statistics.CurrentLiveBytes >= ReleasedSize
                                                            ? Shard.Statistics.CurrentLiveBytes - ReleasedSize
                                                            : 0;
                    if (Event.FromOS) {
                        ++Shard.Statistics.OsReleaseCount;
                    }
                    break;
                }

                case MemoryEventType::ThreadCacheHit:
                    ++Shard.Statistics.ThreadCacheHitCount;
                    break;

                case MemoryEventType::ThreadCacheMiss:
                    ++Shard.Statistics.ThreadCacheMissCount;
                    break;

                case MemoryEventType::CentralFetch:
                    ++Shard.Statistics.CentralFetchCount;
                    break;

                case MemoryEventType::CentralReturn:
                    ++Shard.Statistics.CentralReturnCount;
                    break;

                case MemoryEventType::GuardCorruption:
                    ++Shard.Statistics.GuardCorruptionCount;
                    addIssueLocked(
                                   Shard,
                                   EMemoryIssueType::GuardCorruption,
                                   EHookAllocationOp::Unknown,
                                   reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                   Event.Size,
                                   Event.Alignment,
                                   "Guard bytes were corrupted before deallocation.",
                                   {},
                                   Event.Timestamp,
                                   threadIdFrom(Event.ThreadId));
                    break;

                case MemoryEventType::UseAfterFree:
                    ++Shard.Statistics.UseAfterFreeCount;
                    addIssueLocked(
                                   Shard,
                                   EMemoryIssueType::UseAfterFree,
                                   EHookAllocationOp::Unknown,
                                   reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                   Event.Size,
                                   Event.Alignment,
                                   "Use-after-free detected from allocator quarantine validation.",
                                   {},
                                   Event.Timestamp,
                                   threadIdFrom(Event.ThreadId));
                    break;

                case MemoryEventType::DoubleFree:
                    ++Shard.Statistics.DoubleFreeCount;
                    addIssueLocked(
                                   Shard,
                                   EMemoryIssueType::DoubleFree,
                                   EHookAllocationOp::Unknown,
                                   reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                   Event.Size,
                                   Event.Alignment,
                                   "Double free detected: block was released again after its header was invalidated.",
                                   {},
                                   Event.Timestamp,
                                   threadIdFrom(Event.ThreadId));
                    break;

                case MemoryEventType::HeapCorruption:
                    ++Shard.Statistics.HeapCorruptionCount;
                    addIssueLocked(
                                   Shard,
                                   EMemoryIssueType::HeapCorruption,
                                   EHookAllocationOp::Unknown,
                                   reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                   Event.Size,
                                   Event.Alignment,
                                   "Heap consistency check detected structure/content corruption.",
                                   {},
                                   Event.Timestamp,
                                   threadIdFrom(Event.ThreadId));
                    break;

                case MemoryEventType::ValidationError:
                    ++Shard.Statistics.ValidationErrorCount;
                    addIssueLocked(
                                   Shard,
                                   EMemoryIssueType::ValidationError,
                                   EHookAllocationOp::Unknown,
                                   reinterpret_cast<std::uintptr_t>(Event.UserPtr),
                                   Event.Size,
                                   Event.Alignment,
                                   "Allocator validation failed for request/deallocation metadata.",
                                   {},
                                   Event.Timestamp,
                                   threadIdFrom(Event.ThreadId));
                    break;

                default:
                    break;
            }
        }
    }

    void recordHookAllocation(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        HookSuppressionScope Scope;
        TrackerShard &       Shard = Shards[shardIndexFor(Ptr)];
        std::lock_guard      Lock(Shard.Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = impl::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        ++Shard.Statistics.HookEventCount;
        ++Shard.Statistics.HookAllocationCount;
        updateHookOperationCountersLocked(Shard, Operation);

        appendTimelineLocked(
                             Shard,
                             hookOpName(Operation),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(Ptr),
                             Size,
                             Alignment,
                             0,
                             0);

        recordHookAllocationNoLock(Shard, Operation, Ptr, Size, Alignment, Now, Tid, Caller);
    }

    void recordHookFree(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        HookSuppressionScope Scope;
        TrackerShard &       Shard = Shards[shardIndexFor(Ptr)];
        std::lock_guard      Lock(Shard.Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = impl::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        ++Shard.Statistics.HookEventCount;
        ++Shard.Statistics.HookFreeCount;
        updateHookOperationCountersLocked(Shard, Operation);

        appendTimelineLocked(
                             Shard,
                             hookOpName(Operation),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(Ptr),
                             Size,
                             Alignment,
                             0,
                             0);

        recordHookFreeNoLock(Shard, Operation, Ptr, Size, Alignment, Caller, Now, Tid);
    }

    void recordHookReallocate(void* OldPtr, void* NewPtr, const size_t NewSize, void* Caller) {
        HookSuppressionScope Scope;
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = impl::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        // 分片化: 新旧指针可能落在不同分片, 各自加锁处理, 避免跨分片持锁.
        {
            TrackerShard &  Shard = Shards[shardIndexFor(NewPtr)];
            std::lock_guard Lock(Shard.Mutex);
            ++Shard.Statistics.HookEventCount;
            ++Shard.Statistics.HookReallocCount;
            updateHookOperationCountersLocked(Shard, EHookAllocationOp::Realloc);

            appendTimelineLocked(
                                 Shard,
                                 hookOpName(EHookAllocationOp::Realloc),
                                 "hook",
                                 Now,
                                 Tid,
                                 reinterpret_cast<std::uintptr_t>(NewPtr),
                                 NewSize,
                                 MemoryTrackerUnknownSize,
                                 0,
                                 0);
        }

        if (OldPtr == nullptr) {
            if (NewPtr) {
                TrackerShard &  Shard = Shards[shardIndexFor(NewPtr)];
                std::lock_guard Lock(Shard.Mutex);
                recordHookAllocationNoLock(Shard, EHookAllocationOp::Realloc, NewPtr, NewSize, MemoryTrackerUnknownSize, Now, Tid, Caller);
            }
            else {
                TrackerShard &  Shard = Shards[shardIndexFor(nullptr)];
                std::lock_guard Lock(Shard.Mutex);
                ++Shard.Statistics.HookAllocationFailureCount;
                addIssueLocked(
                               Shard,
                               EMemoryIssueType::ReallocFailure,
                               EHookAllocationOp::Realloc,
                               reinterpret_cast<std::uintptr_t>(Caller),
                               NewSize,
                               MemoryTrackerUnknownSize,
                               "realloc(nullptr, size) failed to allocate memory.",
                               {},
                               Now,
                               Tid);
            }
            return;
        }

        if (NewPtr == nullptr) {
            TrackerShard &  Shard = Shards[shardIndexFor(OldPtr)];
            std::lock_guard Lock(Shard.Mutex);
            ++Shard.Statistics.HookAllocationFailureCount;
            addIssueLocked(
                           Shard,
                           EMemoryIssueType::ReallocFailure,
                           EHookAllocationOp::Realloc,
                           reinterpret_cast<std::uintptr_t>(OldPtr),
                           NewSize,
                           MemoryTrackerUnknownSize,
                           "realloc failed and old allocation remains active.",
                           {},
                           Now,
                           Tid);
            return;
        }

        if (OldPtr == NewPtr) {
            TrackerShard &  Shard = Shards[shardIndexFor(OldPtr)];
            std::lock_guard Lock(Shard.Mutex);
            if (Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
                // P3 降级: 无逐块明细, 原地 realloc 的尺寸差不可考, 直接返回
                // (分配口径已在 allocation 时计账).
                return;
            }
            auto const Iter = Shard.ActiveAllocations.find(OldPtr);
            if (Iter == Shard.ActiveAllocations.end()) {
                ++Shard.Statistics.InvalidFreeCount;
                addIssueLocked(
                               Shard,
                               EMemoryIssueType::InvalidFree,
                               EHookAllocationOp::Realloc,
                               reinterpret_cast<std::uintptr_t>(OldPtr),
                               NewSize,
                               MemoryTrackerUnknownSize,
                               "realloc in-place was called on unknown pointer.",
                               {},
                               Now,
                               Tid);
                return;
            }

            if (Iter->second.FromEngineEvent) {
                return;
            }

            const size_t OldSize     = Iter->second.Size;
            Iter->second.Operation   = EHookAllocationOp::Realloc;
            Iter->second.Size        = NewSize;
            Iter->second.TimestampNs = Now;
            Iter->second.ThreadId    = Tid;

            if (NewSize >= OldSize) {
                const size_t Delta             = NewSize - OldSize;
                Shard.Statistics.TotalAllocatedBytes += Delta;
                Shard.Statistics.CurrentLiveBytes    += Delta;
                updatePeak(Shard.Statistics.PeakLiveBytes, Shard.Statistics.CurrentLiveBytes);
            }
            else {
                const size_t Delta          = OldSize - NewSize;
                Shard.Statistics.TotalFreedBytes += Delta;
                Shard.Statistics.CurrentLiveBytes = Shard.Statistics.CurrentLiveBytes >= Delta
                                                        ? Shard.Statistics.CurrentLiveBytes - Delta
                                                        : 0;
            }

            return;
        }

        {
            TrackerShard &  Shard = Shards[shardIndexFor(OldPtr)];
            std::lock_guard Lock(Shard.Mutex);
            recordHookFreeNoLock(
                                 Shard,
                                 EHookAllocationOp::Free,
                                 OldPtr,
                                 MemoryTrackerUnknownSize,
                                 MemoryTrackerUnknownSize,
                                 Caller,
                                 Now,
                                 Tid);
        }
        {
            TrackerShard &  Shard = Shards[shardIndexFor(NewPtr)];
            std::lock_guard Lock(Shard.Mutex);
            recordHookAllocationNoLock(Shard, EHookAllocationOp::Realloc, NewPtr, NewSize, MemoryTrackerUnknownSize, Now, Tid, Caller);
        }
    }

    void recordHookAllocationFailure(
        const EHookAllocationOp Operation,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        HookSuppressionScope Scope;
        TrackerShard &       Shard = Shards[shardIndexFor(nullptr)];
        std::lock_guard      Lock(Shard.Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = impl::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();
        ++Shard.Statistics.HookEventCount;
        ++Shard.Statistics.HookAllocationFailureCount;
        appendTimelineLocked(
                             Shard,
                             hookOpName(Operation),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(Caller),
                             Size,
                             Alignment,
                             0,
                             0);
        addIssueLocked(
                       Shard,
                       EMemoryIssueType::AllocationFailure,
                       Operation,
                       reinterpret_cast<std::uintptr_t>(Caller),
                       Size,
                       Alignment,
                       "Hook allocation reported failure.",
                       {},
                       Now,
                       Tid);
    }

    void recordHookAllocationNoLock(
        TrackerShard &          Shard,
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        const uint64_t         TimestampNs,
        const std::uint32_t    ThreadId,
        void*                  Caller) {
        if (!Ptr) {
            ++Shard.Statistics.HookAllocationFailureCount;
            return;
        }

        if (Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
            // P3 降级: 只维护统计口径(未知尺寸的 hook 分配只计块数).
            if (Size != MemoryTrackerUnknownSize) {
                Shard.Statistics.TotalAllocatedBytes += Size;
                Shard.Statistics.CurrentLiveBytes    += Size;
                updatePeak(Shard.Statistics.PeakLiveBytes, Shard.Statistics.CurrentLiveBytes);
            }
            ++Shard.Statistics.CurrentLiveBlocks;
            updatePeak(Shard.Statistics.PeakLiveBlocks, Shard.Statistics.CurrentLiveBlocks);
            (void) Caller;
            return;
        }

        auto Existing = Shard.ActiveAllocations.find(Ptr);
        if (Existing != Shard.ActiveAllocations.end()) {
            if (Existing->second.FromEngineEvent) {
                if (Existing->second.Operation == EHookAllocationOp::Unknown) {
                    Existing->second.Operation = Operation;
                }
                Shard.FreedAllocations.erase(Ptr);
                (void) Caller;
                return;
            }

            ++Shard.Statistics.DoubleAllocationCount;
            addIssueLocked(
                           Shard,
                           EMemoryIssueType::DoubleAllocation,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Size,
                           Alignment,
                           "Pointer was allocated again before being released.",
                           {},
                           TimestampNs,
                           ThreadId);
            Shard.Statistics.CurrentLiveBytes = Shard.Statistics.CurrentLiveBytes >= Existing->second.Size
                                                    ? Shard.Statistics.CurrentLiveBytes - Existing->second.Size
                                                    : 0;
        }
        else {
            ++Shard.Statistics.CurrentLiveBlocks;
            updatePeak(Shard.Statistics.PeakLiveBlocks, Shard.Statistics.CurrentLiveBlocks);
        }

        Shard.Statistics.TotalAllocatedBytes += Size;
        Shard.Statistics.CurrentLiveBytes    += Size;
        updatePeak(Shard.Statistics.PeakLiveBytes, Shard.Statistics.CurrentLiveBytes);

        ActiveAllocation Allocation;
        Allocation.Operation       = Operation;
        Allocation.Size            = Size;
        Allocation.Alignment       = Alignment;
        Allocation.AllocationId    = 0;
        Allocation.TimestampNs     = TimestampNs;
        Allocation.ThreadId        = ThreadId;
        Allocation.FrameIndex      = 0;
        Allocation.ResourceId      = 0;
        Allocation.FromEngineEvent = false;
        Shard.ActiveAllocations[Ptr] = std::move(Allocation);
        Shard.FreedAllocations.erase(Ptr);
        maybeDowngradeToCountOnlyLocked(Shard);
        (void) Caller;
    }

    void recordHookFreeNoLock(
        TrackerShard &          Shard,
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller,
        const uint64_t         TimestampNs,
        const std::uint32_t    ThreadId) {
        if (!Ptr) {
            ++Shard.Statistics.HookNullFreeCount;
            return;
        }

        if (Shard.CountOnlyActiveAllocations.load(std::memory_order_relaxed)) {
            // P3 降级: 以调用方尺寸近似扣减(未知尺寸只计块数), 双重释放/
            // 不匹配检测随逐块明细一并放弃.
            if (Size != MemoryTrackerUnknownSize) {
                Shard.Statistics.TotalFreedBytes += Size;
                Shard.Statistics.CurrentLiveBytes = Shard.Statistics.CurrentLiveBytes >= Size
                                                        ? Shard.Statistics.CurrentLiveBytes - Size
                                                        : 0;
            }
            if (Shard.Statistics.CurrentLiveBlocks > 0) {
                --Shard.Statistics.CurrentLiveBlocks;
            }
            (void) Caller;
            return;
        }

        auto ActiveIter = Shard.ActiveAllocations.find(Ptr);
        if (ActiveIter == Shard.ActiveAllocations.end()) {
            auto FreedIter = Shard.FreedAllocations.find(Ptr);
            if (FreedIter != Shard.FreedAllocations.end()) {
                if (FreedIter->second.FromEngineEvent) {
                    FreedIter->second.FromEngineEvent = false;
                    return;
                }

                ++Shard.Statistics.DoubleFreeCount;
                addIssueLocked(
                               Shard,
                               EMemoryIssueType::DoubleFree,
                               Operation,
                               reinterpret_cast<std::uintptr_t>(Ptr),
                               FreedIter->second.Size,
                               FreedIter->second.Alignment,
                               "Double free detected on a previously released pointer.",
                               FreedIter->second.Payload,
                               TimestampNs,
                               ThreadId);
            }
            else {
                ++Shard.Statistics.InvalidFreeCount;
                addIssueLocked(
                               Shard,
                               EMemoryIssueType::InvalidFree,
                               Operation,
                               reinterpret_cast<std::uintptr_t>(Ptr),
                               Size,
                               Alignment,
                               "Free/delete called for an unknown pointer.",
                               {},
                               TimestampNs,
                               ThreadId);
            }
            return;
        }

        const ActiveAllocation Active = ActiveIter->second;
        if (Active.FromEngineEvent) {
            return;
        }

        const EHookAllocationOp Expected = expectedFreeOperation(Active.Operation);
        if (Expected != EHookAllocationOp::Unknown && Expected != Operation) {
            ++Shard.Statistics.MismatchedFreeFunctionCount;
            addIssueLocked(
                           Shard,
                           EMemoryIssueType::MismatchedFreeFunction,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Active.Size,
                           Active.Alignment,
                           "Mismatched deallocation function for pointer.",
                           {},
                           TimestampNs,
                           ThreadId);
        }

        if (Size != MemoryTrackerUnknownSize && Active.Size != 0 && Size != Active.Size) {
            ++Shard.Statistics.SizeMismatchCount;
            addIssueLocked(
                           Shard,
                           EMemoryIssueType::SizeMismatch,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Size,
                           Active.Alignment,
                           "Sized delete/free size does not match allocation size.",
                           {},
                           TimestampNs,
                           ThreadId);
        }

        if (Alignment != MemoryTrackerUnknownSize &&
            Active.Alignment != MemoryTrackerUnknownSize &&
            Alignment != Active.Alignment) {
            ++Shard.Statistics.AlignmentMismatchCount;
            addIssueLocked(
                           Shard,
                           EMemoryIssueType::AlignmentMismatch,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Active.Size,
                           Alignment,
                           "Aligned delete/free alignment does not match allocation alignment.",
                           {},
                           TimestampNs,
                           ThreadId);
        }

        MemoryPayloadPreview Payload = capturePayloadPreview(Ptr, Active.Size);
        Shard.Statistics.TotalFreedBytes += Active.Size;
        Shard.Statistics.CurrentLiveBytes = Shard.Statistics.CurrentLiveBytes >= Active.Size
                                                ? Shard.Statistics.CurrentLiveBytes - Active.Size
                                                : 0;
        if (Shard.Statistics.CurrentLiveBlocks > 0) {
            --Shard.Statistics.CurrentLiveBlocks;
        }

        FreedAllocation Freed;
        Freed.Sequence        = ++Shard.NextFreedSequence;
        Freed.FreedBy         = Operation;
        Freed.Size            = Active.Size;
        Freed.Alignment       = Active.Alignment;
        Freed.TimestampNs     = TimestampNs;
        Freed.ThreadId        = ThreadId;
        Freed.FromEngineEvent = false;
        Freed.Payload         = Payload;
        rememberFreedAllocationLocked(Shard, Ptr, Freed);

        Shard.ActiveAllocations.erase(ActiveIter);
        (void) Caller;
    }

    static void updatePeak(size_t &Peak, const size_t Current) {
        if (Current > Peak) {
            Peak = Current;
        }
    }

    std::array<TrackerShard, ShardCount> Shards = {};

    std::atomic<size_t> PayloadPreviewBytes            = 32;
    std::atomic<size_t> FreedHistoryLimit              = 8192;
    std::atomic<size_t> MaxTimelineEntries             = MemoryTrackerDefaultMaxTimelineEntries;
    std::atomic<size_t> ActiveAllocationSoftLimitBytes = MemoryTrackerDefaultActiveSoftLimitBytes;
    std::atomic<size_t> IssuesSoftLimit                = MemoryTrackerDefaultIssuesSoftLimit;
    std::atomic<bool>   HookEnabled{false};
};
} // namespace infra::impl

#endif //PICTOR_MEMORYVISIBILITY_HPP
