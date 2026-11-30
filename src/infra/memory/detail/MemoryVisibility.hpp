//
// Created by Administrator on 2026/11/29.
//

#ifndef PICTOR_MEMORYVISIBILITY_HPP
#define PICTOR_MEMORYVISIBILITY_HPP

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <ostream>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <algorithm>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

#include <infra/functions/FileWriter.hpp>

#include <infra/memory/detail/MemoryCommon.hpp>

#if INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING
#   define INFRA_MEM_BENCH_SCOPE(PointValue) ::infra::mem::MemoryBenchScope CoreMemBenchScope_##__LINE__(PointValue)
#   define INFRA_MEM_BENCH_SCOPE_SC(PointValue, SizeClassValue) \
    ::infra::mem::MemoryBenchScope CoreMemBenchScope_##__LINE__(PointValue, static_cast<std::uint16_t>(SizeClassValue))
#else
#   define INFRA_MEM_BENCH_SCOPE(PointValue) ((void)0)
#   define INFRA_MEM_BENCH_SCOPE_SC(PointValue, SizeClassValue) ((void)0)
#endif


#if defined(__GNUC__) || defined(__clang__)
#   define INFRA_MEM_HOOK_RETURN_ADDRESS __builtin_extract_return_addr(__builtin_return_address(0))
#elif defined(_MSC_VER)
#   include <intrin.h>
#   pragma intrinsic(_ReturnAddress)
#   define INFRA_MEM_HOOK_RETURN_ADDRESS _ReturnAddress()
#   else
#   define INFRA_MEM_HOOK_RETURN_ADDRESS ((void*)0)
#endif


namespace infra::mem{
inline constexpr size_t MemoryBenchThreadGroupBucketCount    = 64; // 线程分组统计桶数(按线程哈希分桶)
inline constexpr size_t MemoryBenchSizeClassGroupBucketCount = 64; // size-class 分组统计桶数(覆盖当前 56 个 class 并预留扩展)
inline constexpr size_t MemoryBenchPrintTopThreadGroups      = 4;  // 每个点位打印的线程分组 TopN(按调用次数)


[[nodiscard]] inline uint64_t getTimestampNs() noexcept {
    using clock_type = std::chrono::steady_clock;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now().time_since_epoch()).
        count());
}

enum class EMemoryBenchPoint : uint8_t {
    EngineAllocate = 0,
    EngineDeallocate,
    QuarantineEnqueue,
    QuarantineDrain,
    QuarantineReleaseEntry,
    DedicatedCacheAcquireHit,
    DedicatedCacheAcquireMiss,
    DedicatedCacheRecycle,
    ThreadCacheAllocate,
    ThreadCacheDeallocate,
    ThreadCacheRefillDeferred,
    ThreadCacheSpillDeferred,
    ThreadCacheDrainDeferred,
    ThreadCacheTrimToBudget,
    CentralPoolFetchBatch,
    CentralPoolReturnBatch,
    CentralSpanRegisterPages,
    CentralSpanUnregisterPages,
    PageAllocatorAcquireSpan,
    PageAllocatorReleaseSpan,
    Count
};

#if INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING
struct MemoryBenchCounter {
    std::atomic<uint64_t> Calls   = 0;
    std::atomic<uint64_t> TotalNs = 0;
    std::atomic<uint64_t> MaxNs   = 0;
};

[[nodiscard]] inline std::array<MemoryBenchCounter, static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchCounters() noexcept {
    static std::array<MemoryBenchCounter, static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline std::array<
    std::array<MemoryBenchCounter, MemoryBenchThreadGroupBucketCount>,
    static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchThreadGroupCounters() noexcept {
    static std::array<
        std::array<MemoryBenchCounter, MemoryBenchThreadGroupBucketCount>,
        static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline std::array<
    std::array<MemoryBenchCounter, MemoryBenchSizeClassGroupBucketCount>,
    static_cast<size_t>(EMemoryBenchPoint::Count)> &
getMemoryBenchSizeClassGroupCounters() noexcept {
    static std::array<
        std::array<MemoryBenchCounter, MemoryBenchSizeClassGroupBucketCount>,
        static_cast<size_t>(EMemoryBenchPoint::Count)> Counters{};
    return Counters;
}

[[nodiscard]] inline size_t getMemoryBenchPointIndex(const EMemoryBenchPoint Point) noexcept {
    return static_cast<size_t>(Point);
}

[[nodiscard]] inline size_t getMemoryBenchThreadBucketForCurrentThread() noexcept {
    thread_local const size_t ThreadHash =
        static_cast<size_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return ThreadHash % MemoryBenchThreadGroupBucketCount;
}

inline void getMemoryBenchUpdateCounter(MemoryBenchCounter &Counter, const uint64_t ElapsedNs) noexcept {
    Counter.Calls.fetch_add(1, std::memory_order_relaxed);
    Counter.TotalNs.fetch_add(ElapsedNs, std::memory_order_relaxed);

    uint64_t Max = Counter.MaxNs.load(std::memory_order_relaxed);
    while (Max < ElapsedNs &&
           !Counter.MaxNs.compare_exchange_weak(Max, ElapsedNs, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
}

inline void getMemoryBenchPrintCounterLine(
    const char*    Prefix,
    const char*    Name,
    const uint64_t Calls,
    const uint64_t TotalNs,
    const uint64_t MaxNs) noexcept {
    if (Calls == 0) {
        return;
    }

    const double AvgNs   = static_cast<double>(TotalNs) / static_cast<double>(Calls);
    const double TotalMs = static_cast<double>(TotalNs) / 1000000.0;
    std::printf(
                "[MEM-BENCH] %s %-30s calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                Prefix,
                Name,
                static_cast<unsigned long long>(Calls),
                TotalMs,
                AvgNs,
                static_cast<unsigned long long>(MaxNs));
}

[[nodiscard]] inline const char *getMemoryBenchPointName(const EMemoryBenchPoint Point) noexcept {
    switch (Point) {
        case EMemoryBenchPoint::EngineAllocate:
            return "engine.allocate";
        case EMemoryBenchPoint::EngineDeallocate:
            return "engine.deallocate";
        case EMemoryBenchPoint::QuarantineEnqueue:
            return "quarantine.enqueue";
        case EMemoryBenchPoint::QuarantineDrain:
            return "quarantine.drain";
        case EMemoryBenchPoint::QuarantineReleaseEntry:
            return "quarantine.release_entry";
        case EMemoryBenchPoint::DedicatedCacheAcquireHit:
            return "dedicated_cache.acquire_hit";
        case EMemoryBenchPoint::DedicatedCacheAcquireMiss:
            return "dedicated_cache.acquire_miss";
        case EMemoryBenchPoint::DedicatedCacheRecycle:
            return "dedicated_cache.recycle";
        case EMemoryBenchPoint::ThreadCacheAllocate:
            return "thread_cache.allocate";
        case EMemoryBenchPoint::ThreadCacheDeallocate:
            return "thread_cache.deallocate";
        case EMemoryBenchPoint::ThreadCacheRefillDeferred:
            return "thread_cache.refill_deferred";
        case EMemoryBenchPoint::ThreadCacheSpillDeferred:
            return "thread_cache.spill_deferred";
        case EMemoryBenchPoint::ThreadCacheDrainDeferred:
            return "thread_cache.drain_deferred";
        case EMemoryBenchPoint::ThreadCacheTrimToBudget:
            return "thread_cache.trim_to_budget";
        case EMemoryBenchPoint::CentralPoolFetchBatch:
            return "central_pool.fetch_batch";
        case EMemoryBenchPoint::CentralPoolReturnBatch:
            return "central_pool.return_batch";
        case EMemoryBenchPoint::CentralSpanRegisterPages:
            return "central_pool.register_span_pages";
        case EMemoryBenchPoint::CentralSpanUnregisterPages:
            return "central_pool.unregister_span_pages";
        case EMemoryBenchPoint::PageAllocatorAcquireSpan:
            return "page_allocator.acquire_span";
        case EMemoryBenchPoint::PageAllocatorReleaseSpan:
            return "page_allocator.release_span";
        default:
            return "unknown";
    }
}

inline void memoryBenchPrintSummary() noexcept {
    static std::mutex            PrintMutex;
    std::unique_lock<std::mutex> Lock(PrintMutex, std::try_to_lock);
    if (!Lock.owns_lock()) {
        return;
    }

    auto &Counters          = getMemoryBenchCounters();
    auto &ThreadCounters    = getMemoryBenchThreadGroupCounters();
    auto &SizeClassCounters = getMemoryBenchSizeClassGroupCounters();
    std::printf("[MEM-BENCH] -------- allocator timing summary --------\n");
    for (size_t I = 0; I < Counters.size(); ++I) {
        const uint64_t Calls = Counters[I].Calls.load(std::memory_order_relaxed);
        if (Calls == 0) {
            continue;
        }

        const uint64_t TotalNs = Counters[I].TotalNs.load(std::memory_order_relaxed);
        const uint64_t MaxNs   = Counters[I].MaxNs.load(std::memory_order_relaxed);
        getMemoryBenchPrintCounterLine(
                                    "[all]",
                                    getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                                    Calls,
                                    TotalNs,
                                    MaxNs);

        std::array<size_t, MemoryBenchPrintTopThreadGroups> TopThreadBuckets{};
        TopThreadBuckets.fill(std::numeric_limits<size_t>::max());
        for (size_t Rank = 0; Rank < TopThreadBuckets.size(); ++Rank) {
            size_t   BestBucket = std::numeric_limits<size_t>::max();
            uint64_t BestCalls  = 0;
            for (size_t Bucket = 0; Bucket < MemoryBenchThreadGroupBucketCount; ++Bucket) {
                bool AlreadySelected = false;
                for (size_t Prev = 0; Prev < Rank; ++Prev) {
                    if (TopThreadBuckets[Prev] == Bucket) {
                        AlreadySelected = true;
                        break;
                    }
                }

                if (AlreadySelected) {
                    continue;
                }

                const uint64_t BucketCalls =
                    ThreadCounters[I][Bucket].Calls.load(std::memory_order_relaxed);
                if (BucketCalls > BestCalls) {
                    BestCalls  = BucketCalls;
                    BestBucket = Bucket;
                }
            }

            if (BestBucket == std::numeric_limits<size_t>::max() || BestCalls == 0) {
                break;
            }

            TopThreadBuckets[Rank]      = BestBucket;
            const auto &   Counter      = ThreadCounters[I][BestBucket];
            const uint64_t GroupCalls   = Counter.Calls.load(std::memory_order_relaxed);
            const uint64_t GroupTotalNs = Counter.TotalNs.load(std::memory_order_relaxed);
            const uint64_t GroupMaxNs   = Counter.MaxNs.load(std::memory_order_relaxed);
            const double   GroupAvgNs   = static_cast<double>(GroupTotalNs) / static_cast<double>(GroupCalls);
            std::printf(
                        "[MEM-BENCH] [thread-bucket] %-30s bucket=%llu calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                        getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                        static_cast<unsigned long long>(BestBucket),
                        static_cast<unsigned long long>(GroupCalls),
                        static_cast<double>(GroupTotalNs) / 1000000.0,
                        GroupAvgNs,
                        static_cast<unsigned long long>(GroupMaxNs));
        }

        for (size_t SizeClass = 0; SizeClass < MemoryBenchSizeClassGroupBucketCount; ++SizeClass) {
            const auto &   Counter    = SizeClassCounters[I][SizeClass];
            const uint64_t GroupCalls = Counter.Calls.load(std::memory_order_relaxed);
            if (GroupCalls == 0) {
                continue;
            }

            const uint64_t GroupTotalNs = Counter.TotalNs.load(std::memory_order_relaxed);
            const uint64_t GroupMaxNs   = Counter.MaxNs.load(std::memory_order_relaxed);
            const double   GroupAvgNs   = static_cast<double>(GroupTotalNs) / static_cast<double>(GroupCalls);
            std::printf(
                        "[MEM-BENCH] [size-class] %-30s class=%llu calls=%llu total_ms=%.3f avg_ns=%.1f max_ns=%llu\n",
                        getMemoryBenchPointName(static_cast<EMemoryBenchPoint>(I)),
                        static_cast<unsigned long long>(SizeClass),
                        static_cast<unsigned long long>(GroupCalls),
                        static_cast<double>(GroupTotalNs) / 1000000.0,
                        GroupAvgNs,
                        static_cast<unsigned long long>(GroupMaxNs));
        }
    }
    std::fflush(stdout);
}

inline void getMemoryBenchRecord(
    const EMemoryBenchPoint Point,
    const uint64_t         ElapsedNs,
    const std::uint16_t    SizeClass = InvalidSizeClass) noexcept {
    auto &       Counters          = getMemoryBenchCounters();
    auto &       ThreadCounters    = getMemoryBenchThreadGroupCounters();
    auto &       SizeClassCounters = getMemoryBenchSizeClassGroupCounters();
    const size_t PointIndex        = getMemoryBenchPointIndex(Point);

    getMemoryBenchUpdateCounter(Counters[PointIndex], ElapsedNs);
    getMemoryBenchUpdateCounter(ThreadCounters[PointIndex][getMemoryBenchThreadBucketForCurrentThread()], ElapsedNs);
    if (SizeClass < MemoryBenchSizeClassGroupBucketCount) {
        getMemoryBenchUpdateCounter(SizeClassCounters[PointIndex][SizeClass], ElapsedNs);
    }

    // 摘要不在此打印：周期性打印会在随机分配线程上造成毫秒级卡顿,
    // 且干扰多线程测量.改由 getMemoryBenchPrintSummary() 显式调用
    // (线程退出 onThreadExit / 测试结束).
}

class MemoryBenchScope {
public:
    explicit MemoryBenchScope(
        const EMemoryBenchPoint Point,
        const std::uint16_t    SizeClass = InvalidSizeClass) noexcept
        : Point(Point),
          SizeClass(SizeClass),
          StartNs(getTimestampNs()) {
    }

    ~MemoryBenchScope() noexcept {
        getMemoryBenchRecord(Point, getTimestampNs() - StartNs, SizeClass);
    }

private:
    EMemoryBenchPoint Point;
    std::uint16_t    SizeClass = InvalidSizeClass;
    uint64_t         StartNs   = 0;
};
#else
class MemoryBenchScope {
public:
    constexpr explicit MemoryBenchScope(
        const EMemoryBenchPoint,
        const std::uint16_t = InvalidSizeClass) noexcept {
    }
};

inline void memoryBenchPrintSummary() noexcept {
}
#endif
} // namespace infra::mem


namespace infra{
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
     */
    void onMemoryEvent(const MemoryEvent &Event) {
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
        std::lock_guard                             Lock(Mutex);
        std::vector<std::pair<void *, LeakRecord> > Leaks;
        Leaks.reserve(LiveAllocations.size());
        for (const auto &[ptr, Record]: LiveAllocations) {
            Leaks.emplace_back(ptr, Record);
        }
        return Leaks;
    }

    /**
     * @brief 将当前未解决的泄漏打印到输出流.
     * @param Output  std::ostream&  用于文本泄漏报告的目标流.
     * @usage 在关闭边界显式调用, 而不是依赖析构函数.
     * @return bool  存在泄漏并已打印时为 true.
     */
    [[nodiscard]] bool reportLeaks(std::ostream &Output) const {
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
    std::unordered_map<void *, LeakRecord> LiveAllocations;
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
    uint64_t ReserveCount         = 0;
    uint64_t CommitCount          = 0;
    uint64_t DecommitCount        = 0;
    uint64_t ReleaseCount         = 0;
    uint64_t GuardCorruptionCount = 0;
    uint64_t UseAfterFreeCount    = 0;
    size_t   CurrentBytes         = 0;
    size_t   PeakBytes            = 0;
};

struct AllocatorRuntimeStatsSnapshot {
    size_t DedicatedAllocationCount  = 0;
    size_t DedicatedCacheBucketCount = 0;
    size_t DedicatedCacheBytes       = 0;
    size_t QuarantineEntryCount      = 0;
    size_t QuarantineBytes           = 0;

    size_t PageToSpanEntryCount = 0;

    size_t SpanObjectPoolAllocated  = 0;
    size_t SpanObjectPoolInUse      = 0;
    double SpanObjectPoolUsageRatio = 0.0;

    size_t RegionIndexRegionCount                = 0;
    size_t RegionIndexEntryCount                 = 0;
    size_t RegionIndexLevel1NodesUsed            = 0;
    size_t RegionIndexLevel1NodesCapacity        = 0;
    double RegionIndexLevel1UsageRatio           = 0.0;
    size_t RegionIndexLevel2NodesUsed            = 0;
    size_t RegionIndexLevel2NodesCapacity        = 0;
    double RegionIndexLevel2UsageRatio           = 0.0;
    size_t RegionIndexPoolExhaustionWarningCount = 0;
};

/**
 * @brief 轻量统计观察者：per-thread 桶计数 + 读时聚合.
 * @note 计数按线程哈希写入独立桶(64 桶), 热路径上没有共享计数器竞争；
 *       桶本身为原子计数: 线程哈希冲突时多个线程可能落到同一桶,
 *       原子 fetch_add 保证不丢计数(代价仅为冲突时的 cache-line 竞争).
 *       仅 CurrentBytes/PeakBytes 是共享原子(存活字节必须全局一致).
 *       getSnapshot() 读取普通 uint64_t 桶, 存在良性竞态(结果可能略滞后),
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
    void onMemoryEvent(const MemoryEvent &event) noexcept {
        const size_t Bucket = getThreadBucketIndex();
        switch (event.Type) {
            case MemoryEventType::Allocate:
                Counts[CounterAllocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                CurrentBytes.fetch_add(event.Size, std::memory_order_relaxed);
                updatePeak();
                if (event.FromOS) {
                    Counts[CounterOsAllocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                }
                break;

            case MemoryEventType::Deallocate:
                Counts[CounterDeallocate][Bucket].fetch_add(1, std::memory_order_relaxed);
                subtractCurrentBytes(event.Size);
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

    void updatePeak() noexcept {
        size_t Current = CurrentBytes.load(std::memory_order_relaxed);
        size_t peak    = PeakBytes.load(std::memory_order_relaxed);
        while (Current > peak && !PeakBytes.compare_exchange_weak(peak, Current, std::memory_order_relaxed)) {
        }
    }

    // 带下溢钳制的减法：避免调用方传入错误 size 导致无符号回绕.
    void subtractCurrentBytes(const size_t Delta) noexcept {
        size_t Current = CurrentBytes.load(std::memory_order_relaxed);
        for (;;) {
            const size_t Next = Current >= Delta ? Current - Delta : 0;
            if (CurrentBytes.compare_exchange_weak(
                                                   Current,
                                                   Next,
                                                   std::memory_order_relaxed,
                                                   std::memory_order_relaxed)) {
                break;
            }
        }
    }

    std::array<std::array<std::atomic<std::uint64_t>, ThreadBucketCount>, CounterCount> Counts = {};
    std::atomic<size_t>                                                                    CurrentBytes = 0;
    std::atomic<size_t>                                                                    PeakBytes    = 0;
};


inline constexpr size_t MemoryTrackerUnknownSize               = std::numeric_limits<size_t>::max();
inline constexpr size_t MemoryTrackerDefaultMaxTimelineEntries = 10000;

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
    AllocationFailure,
    ReallocFailure,
};

struct MemoryPayloadPreview {
    size_t      CapturedBytes = 0;
    size_t      OriginalBytes = 0;
    std::string Hex;
};

struct TraceRecord {
    std::string    Name;
    std::string    Source;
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
    std::string          Message;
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
            case EMemoryIssueType::AllocationFailure:
                return "allocation_failure";
            case EMemoryIssueType::ReallocFailure:
                return "realloc_failure";
            default:
                return "unknown";
        }
    }

    static void writeStatistics(const MemoryTrackerStatistics &Stats, FileWriter &Writer) {
        Writer.beginObject();
        Writer.writeKey("engineEventCount");
        Writer.writeUInt(Stats.EngineEventCount);
        Writer.writeKey("hookEventCount");
        Writer.writeUInt(Stats.HookEventCount);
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

    static void writeIssues(const std::vector<MemoryIssueRecord> &Issues, FileWriter &Writer) {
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
        FileWriter &                             Writer) {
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

    static void writeTimeline(const std::vector<TraceRecord> &Timeline, FileWriter &Writer) {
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
     * @return
     *     - void
     */
    void onMemoryEvent(const MemoryEvent &Event) {
        if constexpr (isCompiledEnabled()) {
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
        std::lock_guard Lock(global().Mutex);
        global().PayloadPreviewBytes = Bytes;
    }

    [[nodiscard]] static size_t getPayloadPreviewBytes() {
        std::lock_guard Lock(global().Mutex);
        return global().PayloadPreviewBytes;
    }

    static void setFreedHistoryLimit(const size_t Limit) {
        std::lock_guard Lock(global().Mutex);
        global().FreedHistoryLimit = std::max<size_t>(1, Limit);
        global().trimFreedHistoryLocked();
    }

    [[nodiscard]] static size_t getFreedHistoryLimit() {
        std::lock_guard Lock(global().Mutex);
        return global().FreedHistoryLimit;
    }

    static void setMaxTimelineEntries(const size_t Limit) {
        std::lock_guard Lock(global().Mutex);
        global().MaxTimelineEntries = Limit;
        while (global().Timeline.size() > global().MaxTimelineEntries) {
            global().Timeline.pop_front();
        }
    }

    [[nodiscard]] static size_t getMaxTimelineEntries() {
        std::lock_guard Lock(global().Mutex);
        return global().MaxTimelineEntries;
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
        std::lock_guard      Lock(global().Mutex);
        MemoryTrackerReport  Report;
        Report.Statistics = global().Statistics;
        Report.Timeline.assign(global().Timeline.begin(), global().Timeline.end());
        Report.Issues          = global().Issues;
        Report.LiveAllocations = global().buildLiveAllocationSnapshotLocked();
        return Report;
    }

    [[nodiscard]] MemoryTrackerStatistics getStatistics() const {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(global().Mutex);
        return global().Statistics;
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
        std::lock_guard      Lock(global().Mutex);
        return global().Timeline.size();
    }

    void clear() {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(global().Mutex);
        global().Timeline.clear();
        global().Issues.clear();
        global().ActiveAllocations.clear();
        global().FreedAllocations.clear();
        global().FreedOrder.clear();
        global().Statistics        = {};
        global().NextFreedSequence = 0;
    }

private:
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
    };

    MemoryTracker() = default;

    static void updatePeak(size_t &Peak, const size_t Current) {
        if (Current > Peak) {
            Peak = Current;
        }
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
            default:
                return "Unknown";
        }
    }

    [[nodiscard]] MemoryPayloadPreview capturePayloadPreview(const void* Ptr, const size_t Size) const {
        MemoryPayloadPreview Preview;
        Preview.OriginalBytes = Size;

        if constexpr (!MemoryCompileEnableDebugGuards) {
            return Preview;
        }

        if (!Ptr || Size == 0 || PayloadPreviewBytes == 0) {
            return Preview;
        }

        const size_t CaptureBytes = std::min(Size, PayloadPreviewBytes);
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
        if (MaxTimelineEntries == 0) {
            return;
        }
        Timeline.push_back(std::move(Record));
        if (Timeline.size() > MaxTimelineEntries) {
            Timeline.pop_front();
        }
    }

    void addIssueLocked(
        const EMemoryIssueType       Type,
        const EHookAllocationOp      Operation,
        const std::uintptr_t        Address,
        const size_t                Size,
        const size_t                Alignment,
        const std::string &         Message,
        const MemoryPayloadPreview &Payload,
        const uint64_t              TimestampNs,
        const std::uint32_t         ThreadId) {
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
        Issues.push_back(std::move(Issue));
        ++Statistics.IssueCount;
    }

    void rememberFreedAllocationLocked(void* Ptr, const FreedAllocation &Record) {
        FreedAllocations[Ptr] = Record;
        FreedOrder.push_back(FreedOrderEntry{Ptr, Record.Sequence});
        trimFreedHistoryLocked();
    }

    void trimFreedHistoryLocked() {
        while (FreedOrder.size() > FreedHistoryLimit) {
            const FreedOrderEntry Entry = FreedOrder.front();
            FreedOrder.pop_front();

            auto Iter = FreedAllocations.find(Entry.Ptr);
            if (Iter != FreedAllocations.end() && Iter->second.Sequence == Entry.Sequence) {
                FreedAllocations.erase(Iter);
            }
        }
    }

    [[nodiscard]] std::vector<LiveAllocationRecord> buildLiveAllocationSnapshotLocked() const {
        std::vector<LiveAllocationRecord> Snapshot;
        Snapshot.reserve(ActiveAllocations.size());

        for (const auto &[Ptr, Allocation]: ActiveAllocations) {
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
            Snapshot.push_back(std::move(Record));
        }

        return Snapshot;
    }

    void updateHookOperationCountersLocked(const EHookAllocationOp Operation) {
        switch (Operation) {
            case EHookAllocationOp::New:
                ++Statistics.HookNewCount;
                break;
            case EHookAllocationOp::Delete:
                ++Statistics.HookDeleteCount;
                break;
            case EHookAllocationOp::NewArray:
                ++Statistics.HookNewArrayCount;
                break;
            case EHookAllocationOp::DeleteArray:
                ++Statistics.HookDeleteArrayCount;
                break;
            case EHookAllocationOp::Malloc:
                ++Statistics.HookMallocCount;
                break;
            case EHookAllocationOp::Free:
                ++Statistics.HookFreeFunctionCount;
                break;
            case EHookAllocationOp::Calloc:
                ++Statistics.HookCallocCount;
                break;
            case EHookAllocationOp::AlignedNew:
                ++Statistics.HookAlignedNewCount;
                break;
            case EHookAllocationOp::AlignedDelete:
                ++Statistics.HookAlignedDeleteCount;
                break;
            default:
                break;
        }
    }

    void recordEngineEvent(const MemoryEvent &Event) {
        // 守卫未启用时整个函数体被丢弃, 避免产生不可达代码告警.
        if constexpr (isCompiledEnabled()) {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(Mutex);
        ++Statistics.EngineEventCount;

        appendTimelineLocked(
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
                ++Statistics.AllocateCount;
                Statistics.TotalAllocatedBytes += Event.Size;
                Statistics.CurrentLiveBytes    += Event.Size;
                ++Statistics.CurrentLiveBlocks;
                updatePeak(Statistics.PeakLiveBytes, Statistics.CurrentLiveBytes);
                updatePeak(Statistics.PeakLiveBlocks, Statistics.CurrentLiveBlocks);

                if (Event.FromOS) {
                    ++Statistics.OsAllocateCount;
                }

                if (Event.UserPtr) {
                    auto Existing = ActiveAllocations.find(Event.UserPtr);
                    if (Existing != ActiveAllocations.end() && Existing->second.FromEngineEvent) {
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
                        FreedAllocations.erase(Event.UserPtr);
                        break;
                    }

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
                    ActiveAllocations[Event.UserPtr] = std::move(Allocation);
                    FreedAllocations.erase(Event.UserPtr);
                }
                break;
            }

            case MemoryEventType::Deallocate: {
                size_t ReleasedSize = Event.Size;
                if (Event.UserPtr) {
                    auto ActiveIter = ActiveAllocations.find(Event.UserPtr);
                    if (ActiveIter != ActiveAllocations.end()) {
                        ReleasedSize = ActiveIter->second.Size;

                        FreedAllocation Freed;
                        Freed.Sequence        = ++NextFreedSequence;
                        Freed.FreedBy         = EHookAllocationOp::Unknown;
                        Freed.Size            = ActiveIter->second.Size;
                        Freed.Alignment       = ActiveIter->second.Alignment;
                        Freed.TimestampNs     = Event.Timestamp;
                        Freed.ThreadId        = threadIdFrom(Event.ThreadId);
                        Freed.FromEngineEvent = true;
                        rememberFreedAllocationLocked(Event.UserPtr, Freed);
                        ActiveAllocations.erase(ActiveIter);
                    }
                    else {
                        FreedAllocations.erase(Event.UserPtr);
                    }
                }

                ++Statistics.DeallocateCount;
                Statistics.TotalFreedBytes  += ReleasedSize;
                Statistics.CurrentLiveBytes = Statistics.CurrentLiveBytes >= ReleasedSize
                                                  ? Statistics.CurrentLiveBytes - ReleasedSize
                                                  : 0;
                if (Statistics.CurrentLiveBlocks > 0) {
                    --Statistics.CurrentLiveBlocks;
                }
                if (Event.FromOS) {
                    ++Statistics.OsReleaseCount;
                }
                break;
            }

            case MemoryEventType::ThreadCacheHit:
                ++Statistics.ThreadCacheHitCount;
                break;

            case MemoryEventType::ThreadCacheMiss:
                ++Statistics.ThreadCacheMissCount;
                break;

            case MemoryEventType::CentralFetch:
                ++Statistics.CentralFetchCount;
                break;

            case MemoryEventType::CentralReturn:
                ++Statistics.CentralReturnCount;
                break;

            case MemoryEventType::GuardCorruption:
                ++Statistics.GuardCorruptionCount;
                addIssueLocked(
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
                ++Statistics.UseAfterFreeCount;
                addIssueLocked(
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

            case MemoryEventType::ValidationError:
                ++Statistics.ValidationErrorCount;
                addIssueLocked(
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
        std::lock_guard      Lock(Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = mem::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        ++Statistics.HookEventCount;
        ++Statistics.HookAllocationCount;
        updateHookOperationCountersLocked(Operation);

        appendTimelineLocked(
                             hookOpName(Operation),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(Ptr),
                             Size,
                             Alignment,
                             0,
                             0);

        if (!Ptr) {
            ++Statistics.HookAllocationFailureCount;
            addIssueLocked(
                           EMemoryIssueType::AllocationFailure,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Caller),
                           Size,
                           Alignment,
                           "Hook allocation returned null pointer.",
                           {},
                           Now,
                           Tid);
            return;
        }

        auto Existing = ActiveAllocations.find(Ptr);
        if (Existing != ActiveAllocations.end()) {
            if (Existing->second.FromEngineEvent) {
                if (Existing->second.Operation == EHookAllocationOp::Unknown) {
                    Existing->second.Operation = Operation;
                }
                FreedAllocations.erase(Ptr);
                (void) Caller;
                return;
            }

            ++Statistics.DoubleAllocationCount;
            addIssueLocked(
                           EMemoryIssueType::DoubleAllocation,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Size,
                           Alignment,
                           "Pointer was allocated again before being released.",
                           {},
                           Now,
                           Tid);

            Statistics.CurrentLiveBytes = Statistics.CurrentLiveBytes >= Existing->second.Size
                                              ? Statistics.CurrentLiveBytes - Existing->second.Size
                                              : 0;
        }
        else {
            ++Statistics.CurrentLiveBlocks;
            updatePeak(Statistics.PeakLiveBlocks, Statistics.CurrentLiveBlocks);
        }

        Statistics.TotalAllocatedBytes += Size;
        Statistics.CurrentLiveBytes    += Size;
        updatePeak(Statistics.PeakLiveBytes, Statistics.CurrentLiveBytes);

        ActiveAllocation Allocation;
        Allocation.Operation       = Operation;
        Allocation.Size            = Size;
        Allocation.Alignment       = Alignment;
        Allocation.AllocationId    = 0;
        Allocation.TimestampNs     = Now;
        Allocation.ThreadId        = Tid;
        Allocation.FrameIndex      = 0;
        Allocation.ResourceId      = 0;
        Allocation.FromEngineEvent = false;
        ActiveAllocations[Ptr]     = std::move(Allocation);
        FreedAllocations.erase(Ptr);
        (void) Caller;
    }

    void recordHookFree(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = mem::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        ++Statistics.HookEventCount;
        ++Statistics.HookFreeCount;
        updateHookOperationCountersLocked(Operation);

        appendTimelineLocked(
                             hookOpName(Operation),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(Ptr),
                             Size,
                             Alignment,
                             0,
                             0);

        recordHookFreeNoLock(Operation, Ptr, Size, Alignment, Caller, Now, Tid);
    }

    void recordHookReallocate(void* OldPtr, void* NewPtr, const size_t NewSize, void* Caller) {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = mem::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();

        ++Statistics.HookEventCount;
        ++Statistics.HookReallocCount;
        updateHookOperationCountersLocked(EHookAllocationOp::Realloc);

        appendTimelineLocked(
                             hookOpName(EHookAllocationOp::Realloc),
                             "hook",
                             Now,
                             Tid,
                             reinterpret_cast<std::uintptr_t>(NewPtr),
                             NewSize,
                             MemoryTrackerUnknownSize,
                             0,
                             0);

        if (OldPtr == nullptr) {
            if (NewPtr) {
                recordHookAllocationNoLock(EHookAllocationOp::Realloc, NewPtr, NewSize, MemoryTrackerUnknownSize);
            }
            else {
                ++Statistics.HookAllocationFailureCount;
                addIssueLocked(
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
            ++Statistics.HookAllocationFailureCount;
            addIssueLocked(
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
            auto const Iter = ActiveAllocations.find(OldPtr);
            if (Iter == ActiveAllocations.end()) {
                ++Statistics.InvalidFreeCount;
                addIssueLocked(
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
                Statistics.TotalAllocatedBytes += Delta;
                Statistics.CurrentLiveBytes    += Delta;
                updatePeak(Statistics.PeakLiveBytes, Statistics.CurrentLiveBytes);
            }
            else {
                const size_t Delta          = OldSize - NewSize;
                Statistics.TotalFreedBytes  += Delta;
                Statistics.CurrentLiveBytes = Statistics.CurrentLiveBytes >= Delta
                                                  ? Statistics.CurrentLiveBytes - Delta
                                                  : 0;
            }

            return;
        }

        recordHookFreeNoLock(
                             EHookAllocationOp::Free,
                             OldPtr,
                             MemoryTrackerUnknownSize,
                             MemoryTrackerUnknownSize,
                             Caller,
                             Now,
                             Tid);
        recordHookAllocationNoLock(EHookAllocationOp::Realloc, NewPtr, NewSize, MemoryTrackerUnknownSize);
    }

    void recordHookAllocationFailure(
        const EHookAllocationOp Operation,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller) {
        HookSuppressionScope Scope;
        std::lock_guard      Lock(Mutex);
        if (!HookEnabled.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t      Now = mem::getTimestampNs();
        const std::uint32_t Tid = currentThreadId();
        ++Statistics.HookEventCount;
        ++Statistics.HookAllocationFailureCount;
        appendTimelineLocked(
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
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment) {
        if (!Ptr) {
            ++Statistics.HookAllocationFailureCount;
            return;
        }

        auto Existing = ActiveAllocations.find(Ptr);
        if (Existing != ActiveAllocations.end()) {
            if (Existing->second.FromEngineEvent) {
                if (Existing->second.Operation == EHookAllocationOp::Unknown) {
                    Existing->second.Operation = Operation;
                }
                FreedAllocations.erase(Ptr);
                return;
            }

            ++Statistics.DoubleAllocationCount;
            addIssueLocked(
                           EMemoryIssueType::DoubleAllocation,
                           Operation,
                           reinterpret_cast<std::uintptr_t>(Ptr),
                           Size,
                           Alignment,
                           "Pointer was allocated again before being released.",
                           {},
                           mem::getTimestampNs(),
                           currentThreadId());
            Statistics.CurrentLiveBytes = Statistics.CurrentLiveBytes >= Existing->second.Size
                                              ? Statistics.CurrentLiveBytes - Existing->second.Size
                                              : 0;
        }
        else {
            ++Statistics.CurrentLiveBlocks;
            updatePeak(Statistics.PeakLiveBlocks, Statistics.CurrentLiveBlocks);
        }

        Statistics.TotalAllocatedBytes += Size;
        Statistics.CurrentLiveBytes    += Size;
        updatePeak(Statistics.PeakLiveBytes, Statistics.CurrentLiveBytes);

        ActiveAllocation Allocation;
        Allocation.Operation       = Operation;
        Allocation.Size            = Size;
        Allocation.Alignment       = Alignment;
        Allocation.AllocationId    = 0;
        Allocation.TimestampNs     = mem::getTimestampNs();
        Allocation.ThreadId        = currentThreadId();
        Allocation.FromEngineEvent = false;
        ActiveAllocations[Ptr]     = std::move(Allocation);
        FreedAllocations.erase(Ptr);
    }

    void recordHookFreeNoLock(
        const EHookAllocationOp Operation,
        void*                  Ptr,
        const size_t           Size,
        const size_t           Alignment,
        void*                  Caller,
        const uint64_t         TimestampNs,
        const std::uint32_t    ThreadId) {
        if (!Ptr) {
            ++Statistics.HookNullFreeCount;
            return;
        }

        auto ActiveIter = ActiveAllocations.find(Ptr);
        if (ActiveIter == ActiveAllocations.end()) {
            auto FreedIter = FreedAllocations.find(Ptr);
            if (FreedIter != FreedAllocations.end()) {
                if (FreedIter->second.FromEngineEvent) {
                    FreedIter->second.FromEngineEvent = false;
                    return;
                }

                ++Statistics.DoubleFreeCount;
                addIssueLocked(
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
                ++Statistics.InvalidFreeCount;
                addIssueLocked(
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
            ++Statistics.MismatchedFreeFunctionCount;
            addIssueLocked(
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
            ++Statistics.SizeMismatchCount;
            addIssueLocked(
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
            ++Statistics.AlignmentMismatchCount;
            addIssueLocked(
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
        Statistics.TotalFreedBytes   += Active.Size;
        Statistics.CurrentLiveBytes  = Statistics.CurrentLiveBytes >= Active.Size
                                           ? Statistics.CurrentLiveBytes - Active.Size
                                           : 0;
        if (Statistics.CurrentLiveBlocks > 0) {
            --Statistics.CurrentLiveBlocks;
        }

        FreedAllocation Freed;
        Freed.Sequence        = ++NextFreedSequence;
        Freed.FreedBy         = Operation;
        Freed.Size            = Active.Size;
        Freed.Alignment       = Active.Alignment;
        Freed.TimestampNs     = TimestampNs;
        Freed.ThreadId        = ThreadId;
        Freed.FromEngineEvent = false;
        Freed.Payload         = Payload;
        rememberFreedAllocationLocked(Ptr, Freed);

        ActiveAllocations.erase(ActiveIter);
        (void) Caller;
    }

    mutable std::mutex                           Mutex;
    std::unordered_map<void *, ActiveAllocation> ActiveAllocations;
    std::unordered_map<void *, FreedAllocation>  FreedAllocations;
    std::deque<FreedOrderEntry>                  FreedOrder;
    std::deque<TraceRecord>                      Timeline;
    std::vector<MemoryIssueRecord>               Issues;
    MemoryTrackerStatistics                      Statistics;

    size_t            PayloadPreviewBytes = 32;
    size_t            FreedHistoryLimit   = 8192;
    size_t            MaxTimelineEntries  = MemoryTrackerDefaultMaxTimelineEntries;
    uint64_t          NextFreedSequence   = 0;
    std::atomic<bool> HookEnabled{false};
};
} // namespace infra

#endif //PICTOR_MEMORYVISIBILITY_HPP
