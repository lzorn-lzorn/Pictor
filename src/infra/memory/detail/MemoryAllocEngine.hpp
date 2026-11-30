//
// MemoryAllocEngine.hpp — 内存分配管线编排器(声明 + 模板实现)
//
// 本头文件只保留必须内联的部分:
//   * 生命周期模板入口 allocateWithLifetime / deallocateWithLifetime;
//   * 模板化分配路径 allocateRawBlock / freeSmallBlock / releaseSmallBlock /
//     enqueueSmallBlockQuarantine / acquireDedicatedRegion;
//   * 类声明与成员布局.
// 其余实现全部位于 MemoryAllocEngine.cpp, 以缩短编译依赖与头文件体量。
//
// 对外统一入口见 infra/memory/MemoryAllocator.hpp (AllocatorFacade)。
//

#ifndef PICTOR_MEMORYALLOCENGINE_HPP
#define PICTOR_MEMORYALLOCENGINE_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32) && (defined(__linux__) || defined(__APPLE__))
#include <execinfo.h>
#endif

#include <infra/memory/detail/ThreadCache.hpp>
#include <infra/containers/MPMCQueue.hpp>

namespace infra::mem{
inline constexpr size_t MemoryFacadeMaxDedicatedShardCount       = 64;   // dedicated 元数据分片上限.
inline constexpr size_t MemoryFacadeMaxQuarantineShardCount      = 64;   // quarantine 分片上限.
inline constexpr size_t MemoryFacadeMinShardCount                = 8;    // facade 分片最小值.
inline constexpr size_t MemoryFacadeShardScale                   = 2;    // facade 分片按硬件线程缩放倍数.
inline constexpr size_t MemoryFacadeQuarantineRingCapacity       = 1024; // 每个 quarantine 分片的无锁环容量(需为 2 的幂).
inline constexpr size_t MemoryFacadeDedicatedCacheBucketCount    = 64;   // 大对象缓存桶数量.
inline constexpr size_t MemoryFacadeDedicatedCacheBucketCapacity = 64;   // 每个大对象缓存桶最大缓存条目数.
inline constexpr size_t MemoryFacadeDedicatedCacheMaxProbe       = 4;    // 大对象缓存查找线性探测次数(冲突时最多探测 N 个桶).
inline constexpr size_t MemoryFacadeDedicatedNodeChunkSize       = 256;  // dedicated 元数据节点池每次扩容的节点数.

/**
 * @brief 分配管线编排器：串联校验/布局/分配/初始化/事件通知各阶段.
 * @note 维护全局单例(Self())，并持有 PageAllocator/CentralPool/EventBus 与
 *       dedicated/quarantine 分片结构.非模板实现位于 MemoryAllocEngine.cpp;
 *       对外统一入口为 infra::AllocatorFacade(MemoryAllocator.hpp).
 */
class MemoryAllocatorEngine {
public:
    using RuntimeStats = AllocatorRuntimeStatsSnapshot;

    explicit MemoryAllocatorEngine(const AllocatorConfig &InConfig);

    ~MemoryAllocatorEngine();

    MemoryAllocatorEngine(const MemoryAllocatorEngine &) = delete;

    MemoryAllocatorEngine &operator=(const MemoryAllocatorEngine &) = delete;

    [[nodiscard]] static MemoryAllocatorEngine &Self();

    static void configureBeforeFirstUse(const AllocatorConfig &InConfig);

    [[nodiscard]] void *allocate(const AllocationDescriptor &Descriptor);

    void deallocate(void* Ptr, const AllocationDescriptor &Descriptor) noexcept;

    template<AllocationLifetime Lifetime>
    [[nodiscard]] void *allocateWithLifetime(const AllocationDescriptor &Descriptor) {
        INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::EngineAllocate);

        if (Descriptor.Size == 0) [[unlikely]] {
            return getZeroSizeAllocationPointer();
        }

        const bool HasObservers = EventBus.hasObservers();

        // —— Turbo 直通快路径: Release 构建(无守卫/UAF)、无观察者、对齐 ≤ 16、
        //    小对象、非 Persistent 时, 完全绕过管线(Context 构造/校验/布局/
        //    事件广播), 直接走线程缓存 —— 与 malloc 的 lookaside 快路径同量级.
        //    守卫关闭时 HeaderSize/UserOffset 均为 0, 用户指针即块指针.
        if constexpr (!MemoryCompileEnableDebugGuards && !MemoryCompileEnableUseAfterFreeDetection) {
            if (!HasObservers &&
                Lifetime != AllocationLifetime::Persistent &&
                isPowerOfTwo(Descriptor.Alignment) &&
                Descriptor.Alignment <= SmallBlockAlignment &&
                Descriptor.Size <= MaxSmallAllocation) [[likely]] {
                const std::uint16_t ClassIndex = sizeToClassIndex(Descriptor.Size);
                if (ClassIndex != InvalidSizeClass) {
                    ThreadCache &               Cache    = ThreadCacheRegistry::self();
                    const ThreadCacheAllocation Decision = Cache.allocate(
                                                                          ClassIndex,
                                                                          classIndexToSize(ClassIndex));
                    if (Decision.Block) [[likely]] {
                        void *UserPtr = Decision.Block;
                        if (Descriptor.IsZeroMemory) {
                            std::memset(UserPtr, 0, Descriptor.Size);
                        }
                        return UserPtr;
                    }
                    // 线程缓存与中央池都拿不到块: 与完整管线失败语义一致.
                    return nullptr;
                }
            }
        }

        AllocationContext Context;
        Context.Descriptor    = Descriptor;
        Context.Runtime.Owner = this;

        prepareContext(Context, HasObservers);
        if (!validateRequest(Context)) {
            emitValidationFailure(Context);
            return nullptr;
        }

        if (!buildLayout(Context)) {
            emitValidationFailure(Context);
            return nullptr;
        }

        if (!allocateRawBlock<Lifetime>(Context)) {
            return nullptr;
        }

        initializeLayout(Context);
        emitAllocationEvent(Context);
        Context.Stage            = AllocationStage::Return;
        Context.Result.IsSuccess = true;
        return Context.Runtime.UserPtr;
    }

    template<AllocationLifetime Lifetime>
    void deallocateWithLifetime(void* Ptr, const AllocationDescriptor &Descriptor) noexcept {
        INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::EngineDeallocate);

        if (!Ptr || isZeroSizeAllocationPointer(Ptr)) {
            return;
        }

        const bool HasObservers = EventBus.hasObservers();

        // —— Turbo 直通快路径(与分配侧对称): 直接按调用方尺寸还入线程缓存,
        //    跳过 Context/校验/布局/页表反查. Release 契约: 尺寸/对齐必须与
        //    分配时一致(AllocatorFacade 文档已声明).
        if constexpr (!MemoryCompileEnableDebugGuards && !MemoryCompileEnableUseAfterFreeDetection) {
            if (!HasObservers &&
                Lifetime != AllocationLifetime::Persistent &&
                isPowerOfTwo(Descriptor.Alignment) &&
                Descriptor.Alignment <= SmallBlockAlignment &&
                Descriptor.Size <= MaxSmallAllocation) [[likely]] {
                const std::uint16_t ClassIndex = sizeToClassIndex(Descriptor.Size);
                if (ClassIndex != InvalidSizeClass) {
                    ThreadCacheRegistry::self().deallocate(
                                                           ClassIndex,
                                                           classIndexToSize(ClassIndex),
                                                           Ptr);
                    return;
                }
            }
        }

        AllocationContext Context;
        Context.Descriptor      = Descriptor;
        Context.Runtime.Owner   = this;
        Context.Runtime.UserPtr = static_cast<std::byte *>(Ptr);

        prepareContext(Context, HasObservers);
        if (!validateRequest(Context)) {
            emitValidationFailure(Context);
            return;
        }

        if (!buildLayout(Context)) {
            emitValidationFailure(Context);
            return;
        }

        // @note 多线程释放热路径优化: Release 构建(无调试守卫/UAF 检测)按调用方
        //       size/alignment 直接释放, 跳过页表反查 — 每线程释放路径零共享
        //       争用.调用方契约: 必须传入与分配时一致的 Size/Alignment
        //       (AllocatorFacade 已声明).
        constexpr bool ReleaseFastPath =
            !MemoryCompileEnableDebugGuards && !MemoryCompileEnableUseAfterFreeDetection;

        if constexpr (ReleaseFastPath) {
            if (!Context.Layout.IsSmallAllocation) {
                if (releaseDedicatedBlock(Context)) {
                    emitDeallocationEvent(Context);
                    return;
                }

                emitValidationFailure(Context);
                return;
            }
        }
        else {
            // 调试构建: 不信任调用方 size/alignment, 经页映射反查真实 span.
            const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Context.Runtime.UserPtr);
            if (Probe.Valid) {
                // 失配纠正(描述符原判为 dedicated 或 class 与真实不符)时绕过
                // quarantine: 块未被 poison, 扫描会产生假 UAF 事件.
                Context.Layout.LayoutWasCorrected =
                    Context.Layout.SizeClassIndex == InvalidSizeClass ||
                    Probe.SizeClassIndex != Context.Layout.SizeClassIndex;
                Context.Layout.IsSmallAllocation = true;
                applyProbeToLayout(Context, Probe);
            }
            else {
                // 指针不在任何存活小对象 span 中: 可能是大对象/高对齐分配,
                // 而调用方传入了小对象尺寸 — 回退 dedicated 表查找,
                // 修复"描述符尺寸传错导致 dedicated 块无法释放"的问题.
                if (releaseDedicatedBlock(Context)) {
                    emitDeallocationEvent(Context);
                    return;
                }

                emitValidationFailure(Context);
                return;
            }
        }

        // 真实归属：Default/Transient 走线程缓存(可能后续 spill/drain 到中央池),
        // Persistent 直接回中央池.
        Context.Runtime.IsFromThreadCache = Lifetime != AllocationLifetime::Persistent;
        Context.Runtime.IsFromCentralPool = Lifetime == AllocationLifetime::Persistent;

        destroyLayout(Context);
        freeSmallBlock<Lifetime>(Context);
        emitDeallocationEvent(Context);
    }

    static void applyProbeToLayout(AllocationContext &Context, const CentralPool::BlockProbe &Probe) noexcept;

    MemoryEventBus &getEventBus() noexcept;

    [[nodiscard]] std::uint32_t getCurrentFrame() const noexcept;

    void setCurrentFrame(const std::uint32_t Frame) noexcept;

    void onThreadExit() noexcept;

    [[nodiscard]] size_t prewarm(const std::vector<MemoryPrewarmRequest> &Requests);

    void flushDeferredFrees() noexcept;

    [[nodiscard]] RuntimeStats getRuntimeStats() noexcept;

    // ---- 内部系统外部封装(供 infra::AllocatorFacade 转发) ---------------------

    /** @brief 页分配器使用的系统页大小. */
    [[nodiscard]] size_t getPageSize() const noexcept;

    /** @brief 从内部 PageAllocator 切出一块连续页(供子系统页级分配). */
    [[nodiscard]] PageSpan acquirePages(size_t PageCount);

    /** @brief 归还 acquirePages 取得的页 span. */
    void releasePages(const PageSpan &Span) noexcept;

    /** @brief 中央池 page->span 映射与 span 对象池统计. */
    [[nodiscard]] CentralPool::PageToSpanPoolStats getCentralPoolStats();

    /** @brief 当前线程 ThreadCache 保留字节数(无缓存时为 0, 不创建). */
    [[nodiscard]] size_t getCurrentThreadCacheBytes() noexcept;

    /** @brief 当前线程 ThreadCache deferred 保留字节数(无缓存时为 0, 不创建). */
    [[nodiscard]] size_t getCurrentThreadCacheDeferredBytes() noexcept;

private:
    struct DedicatedAllocation {
        VirtualRegion      Region;
        size_t             UserOffset         = 0;
        size_t             RequestedSize      = 0;
        size_t             RequestedAlignment = 0;
        AllocationLifetime Lifetime           = AllocationLifetime::Default;
    };

    struct SmallBlockQuarantineEntry {
        std::byte*         RawPtr         = nullptr;
        size_t             UserOffset     = 0;
        size_t             UserSize       = 0;
        size_t             BlockSize      = 0;
        std::uint16_t      SizeClassIndex = InvalidSizeClass;
        uint64_t           AllocationId   = 0;
        std::uint32_t      FrameIndex     = 0;
        std::uint32_t      ResourceId     = 0;
        AllocationLifetime Lifetime       = AllocationLifetime::Default;
    };

    static_assert(std::is_nothrow_move_constructible_v<SmallBlockQuarantineEntry>);
    static_assert(std::is_nothrow_move_assignable_v<SmallBlockQuarantineEntry>);

    static constexpr size_t MaxDedicatedShardCount       = MemoryFacadeMaxDedicatedShardCount;
    static constexpr size_t MaxQuarantineShardCount      = MemoryFacadeMaxQuarantineShardCount;
    static constexpr size_t DedicatedCacheBucketCount    = MemoryFacadeDedicatedCacheBucketCount;
    static constexpr size_t DedicatedCacheBucketCapacity =
        MemoryFacadeDedicatedCacheBucketCapacity;
    static constexpr size_t QuarantineRingCapacity = MemoryFacadeQuarantineRingCapacity;

    struct DedicatedAllocationNode {
        DedicatedAllocation      Record;
        DedicatedAllocationNode* NextFree = nullptr;
    };

    struct DedicatedAllocationNodeChunk {
        DedicatedAllocationNode*      Nodes = nullptr;
        DedicatedAllocationNodeChunk* Next  = nullptr;
    };

    struct DedicatedAllocationShard {
        SpinLock Mutex;
        // 大对象 user 指针 -> 元数据节点，访问均在 Shard.Mutex 保护下.
        std::unordered_map<uintptr_t, DedicatedAllocationNode *> Allocations;
    };

    // dedicated 元数据节点池分片(须在使用处之前声明).
    static constexpr size_t DedicatedNodePoolShardCount = 16;

    struct DedicatedNodePoolShard {
        SpinLock                      Mutex;
        DedicatedAllocationNode*      FreeList = nullptr;
        DedicatedAllocationNodeChunk* Chunks   = nullptr;
    };

    struct QuarantineShard {
        MPMCQueue<SmallBlockQuarantineEntry, QuarantineRingCapacity> Entries;
        std::atomic<size_t>                                     Bytes = 0;
    };

    struct DedicatedRegionCacheBucket {
        SpinLock                                                Mutex;
        size_t                                                  SizeKey = 0;
        std::uint16_t                                           Count   = 0;
        std::array<VirtualRegion, DedicatedCacheBucketCapacity> Regions{};
    };

    static AllocatorConfig &getGlobalConfig();

    static std::atomic<bool> &SelfConstructed();

    [[nodiscard]] static void *getZeroSizeAllocationPointer() noexcept;

    [[nodiscard]] static bool isZeroSizeAllocationPointer(const void* Ptr) noexcept;

    void prepareContext(AllocationContext &Context, const bool FillObserverMetadata);

    [[nodiscard]] bool validateRequest(AllocationContext &Context);

    [[nodiscard]] bool buildLayout(AllocationContext &Context);

    template<AllocationLifetime Lifetime>
    [[nodiscard]] bool allocateRawBlock(AllocationContext &Context) {
        Context.Stage = AllocationStage::Allocate;

        if (Context.Layout.IsSmallAllocation) {
            if constexpr (Lifetime == AllocationLifetime::Persistent) {
                void*               Block   = nullptr;
                const std::uint32_t fetched = CentralPool.fetchBatch(
                                                                     Context.Layout.SizeClassIndex,
                                                                     &Block,
                                                                     1);

                if (fetched == 0 || !Block) {
                    Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                    return false;
                }

                Context.Runtime.RawPtr            = static_cast<std::byte *>(Block);
                Context.Runtime.UserPtr           = Context.Runtime.RawPtr + Context.Layout.UserOffset;
                Context.Runtime.IsFromThreadCache = false;
                Context.Runtime.IsFromCentralPool = true;
                Context.Result.IsSuccess          = true;
                return true;
            }
            else {
                ThreadCache &               Cache    = ThreadCacheRegistry::self();
                const ThreadCacheAllocation Decision = Cache.allocate(
                                                                      Context.Layout.SizeClassIndex,
                                                                      Context.Layout.BlockSize);

                if (!Decision.Block) {
                    Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                    return false;
                }

                Context.Runtime.RawPtr            = static_cast<std::byte *>(Decision.Block);
                Context.Runtime.UserPtr           = Context.Runtime.RawPtr + Context.Layout.UserOffset;
                Context.Runtime.IsFromThreadCache = Decision.Hit;
                Context.Runtime.IsFromCentralPool = Decision.FromCentral;
                Context.Result.IsSuccess          = true;
                return true;
            }
        }

        VirtualRegion Region = acquireDedicatedRegion<Lifetime>(Context.Layout.TotalSize);

        if (!Region.isValid()) {
            Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
            return false;
        }

        // reserveAndCommit 返回的区域已提交; 缓存命中路径的区域在入缓存前已
        // decommit, 仍需显式提交.
        if (Region.CommittedSize.load(std::memory_order_relaxed) < Region.ReservedSize) {
            if (!VirtualMemory::commit(Region, 0, Region.ReservedSize)) {
                VirtualMemory::release(Region);
                Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                return false;
            }
        }

        const uintptr_t RawAddress     = reinterpret_cast<uintptr_t>(Region.Base);
        const uintptr_t MinUserAddress = RawAddress + Context.Layout.HeaderSize + Context.Layout.FrontGuard;
        const uintptr_t UserAddress    = alignup(MinUserAddress, Context.Descriptor.Alignment);
        const size_t    UserOffset     = static_cast<size_t>(UserAddress - RawAddress);

        size_t RequiredTail = 0;
        if (!checkedAdd(UserOffset, Context.Descriptor.Size, RequiredTail) ||
            !checkedAdd(RequiredTail, Context.Layout.BackGuard, RequiredTail) ||
            RequiredTail > Region.ReservedSize) {
            VirtualMemory::release(Region);
            Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
            return false;
        }

        Context.Layout.UserOffset = UserOffset;
        Context.Layout.TotalSize  = Region.ReservedSize;
        Context.Runtime.RawPtr    = Region.Base;
        Context.Runtime.UserPtr   = reinterpret_cast<std::byte *>(UserAddress);
        Context.Runtime.IsFromOS  = true;

        DedicatedAllocation Record;
        Record.Region             = Region;
        Record.UserOffset         = UserOffset;
        Record.RequestedSize      = Context.Descriptor.Size;
        Record.RequestedAlignment = Context.Descriptor.Alignment;
        Record.Lifetime           = Lifetime;

        DedicatedAllocationNode* Node = acquireDedicatedAllocationNode();
        if (!Node) {
            VirtualMemory::release(Region);
            Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
            return false;
        }
        Node->Record = Record;

        {
            auto &[Mutex, Allocations] = getDedicatedAllocationShard(Context.Runtime.UserPtr);

            std::lock_guard Lock(Mutex);
            const uint64_t  Key            = dedicatedAllocationKey(Context.Runtime.UserPtr);
            if (const auto [It, Inserted] = Allocations.emplace(Key, Node); !Inserted) {
                releaseDedicatedAllocationNode(Node);
                VirtualMemory::release(Region);
                Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                return false;
            }
        }

        Context.Result.IsSuccess = true;
        return true;
    }

    void initializeLayout(AllocationContext &Context);

    void destroyLayout(AllocationContext &Context) noexcept;

    template<AllocationLifetime Lifetime>
    void freeSmallBlock(AllocationContext &Context) {
        Context.Stage = AllocationStage::Free;
        // 失配纠正过的释放绕过 quarantine：块未被 poison, 扫描会产生假 UAF 事件.
        if (!Context.Layout.LayoutWasCorrected && shouldQuarantineSmallBlock(Context)) {
            enqueueSmallBlockQuarantine<Lifetime>(Context);
            return;
        }

        releaseSmallBlock<Lifetime>(
                                    Context.Layout.SizeClassIndex,
                                    Context.Layout.BlockSize,
                                    Context.Runtime.RawPtr);
    }

    [[nodiscard]] bool releaseDedicatedBlock(AllocationContext &Context) noexcept;

    template<AllocationLifetime Lifetime>
    void releaseSmallBlock(
        const std::uint16_t SizeClassIndex,
        const size_t        BlockSize,
        std::byte*          RawPtr) {
        if (!RawPtr || SizeClassIndex == InvalidSizeClass) {
            return;
        }

        if constexpr (Lifetime == AllocationLifetime::Persistent) {
            *reinterpret_cast<void **>(RawPtr) = nullptr;
            CentralPool.returnBatch(SizeClassIndex, RawPtr, 1);
            return;
        }
        else {
            ThreadCacheRegistry::self().deallocate(SizeClassIndex, BlockSize, RawPtr);
        }
    }

    [[nodiscard]] bool shouldQuarantineSmallBlock(const AllocationContext &Context) const noexcept;

    template<AllocationLifetime Lifetime>
    void enqueueSmallBlockQuarantine(const AllocationContext &Context) {
        INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::QuarantineEnqueue, Context.Layout.SizeClassIndex);

        SmallBlockQuarantineEntry Entry;
        Entry.RawPtr           = Context.Runtime.RawPtr;
        Entry.UserOffset       = Context.Layout.UserOffset;
        Entry.UserSize         = Context.Descriptor.Size;
        Entry.BlockSize        = Context.Layout.BlockSize;
        Entry.SizeClassIndex   = Context.Layout.SizeClassIndex;
        Entry.AllocationId     = Context.Metadata.AllocationId;
        Entry.FrameIndex       = Context.Metadata.FrameIndex;
        Entry.ResourceId       = Context.Metadata.ResourceId;
        Entry.Lifetime         = Lifetime;
        QuarantineShard &Shard = getQuarantineShardForCurrentThread();
        if (!Shard.Entries.tryPush(Entry)) {
            const auto Popped = Shard.Entries.tryPop();
            if (Popped) {
                const SmallBlockQuarantineEntry Evicted = *Popped;
                Shard.Bytes.fetch_sub(Evicted.BlockSize, std::memory_order_relaxed);
                releaseSingleQuarantineEntry(Evicted);
            }

            if (!Shard.Entries.tryPush(Entry)) {
                releaseSmallBlock<Lifetime>(
                                            Entry.SizeClassIndex,
                                            Entry.BlockSize,
                                            Entry.RawPtr);
                return;
            }
        }

        Shard.Bytes.fetch_add(Entry.BlockSize, std::memory_order_relaxed);

        if constexpr (!MemoryCompileQuarantineReleaseOnlyOnFlush) {
            drainQuarantineShard(Shard, false);
        }
    }

    void drainQuarantineShard(QuarantineShard &Shard, const bool ForceAll);

    void releaseSingleQuarantineEntry(const SmallBlockQuarantineEntry &Entry);

    [[nodiscard]] bool isQuarantinePatternIntact(const SmallBlockQuarantineEntry &Entry) const noexcept;

    void flushQuarantine() noexcept;

    template<AllocationLifetime Lifetime>
    [[nodiscard]] VirtualRegion acquireDedicatedRegion(const size_t Bytes) {
        if constexpr (Lifetime == AllocationLifetime::Transient) {
            if (Config.EnableDedicatedRegionCache) {
                const size_t     NormalizedSize = normalizeDedicatedCacheSize(Bytes);
                constexpr size_t MaxProbe       = MemoryFacadeDedicatedCacheMaxProbe;
                for (size_t Probe = 0; Probe < MaxProbe; ++Probe) {
                    DedicatedRegionCacheBucket &Bucket =
                        DedicatedRegionCache[(dedicatedRegionCacheBucketIndex(Bytes) + Probe) %
                                             DedicatedCacheBucketCount];
                    std::lock_guard<SpinLock> Lock(Bucket.Mutex);

                    if (Bucket.Count == 0 && Bucket.SizeKey != 0 && Bucket.SizeKey != NormalizedSize) {
                        Bucket.SizeKey = NormalizedSize;
                    }

                    if (Bucket.SizeKey == NormalizedSize && Bucket.Count > 0) {
                        INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::DedicatedCacheAcquireHit);

                        VirtualRegion Region             = Bucket.Regions[Bucket.Count - 1];
                        Bucket.Regions[Bucket.Count - 1] = {};
                        --Bucket.Count;
                        DedicatedCacheBytes.fetch_sub(Region.ReservedSize, std::memory_order_relaxed);
                        return Region;
                    }

                    if (Bucket.SizeKey == 0) {
                        break;
                    }
                }
            }
        }

        INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::DedicatedCacheAcquireMiss);
        // reserve + commit 一步完成(1 次 syscall), 节省 dedicated 大对象热路径开销.
        return VirtualMemory::reserveAndCommit(Bytes, Config.EnableHugePage, Config.PreferredNumaNode);
    }

    void releaseDedicatedRegion(VirtualRegion &Region, const AllocationLifetime Lifetime) noexcept;

    void emitAllocationEvent(AllocationContext &Context);

    void emitDeallocationEvent(AllocationContext &Context);

    void emitValidationFailure(AllocationContext &Context);

    void emitGuardCorruption(AllocationContext &Context) noexcept;

    void emitUseAfterFree(const SmallBlockQuarantineEntry &Entry) noexcept;

    [[nodiscard]] std::uint32_t captureStackId() const noexcept;

    [[nodiscard]] static uint64_t generateAllocationId() noexcept;

    [[nodiscard]] static size_t determineShardCount(const size_t MaxShardCount) noexcept;

    [[nodiscard]] static uint64_t dedicatedAllocationKey(const void* Ptr) noexcept;

    [[nodiscard]] static size_t dedicatedNodePoolShardIndexForCurrentThread() noexcept;

    [[nodiscard]] DedicatedAllocationNode *acquireDedicatedAllocationNode() noexcept;

    void releaseDedicatedAllocationNode(DedicatedAllocationNode* Node) noexcept;

    [[nodiscard]] bool growDedicatedNodePoolLocked(DedicatedNodePoolShard &Pool);

    void releaseDedicatedNodeChunks() noexcept;

    [[nodiscard]] static size_t normalizeDedicatedCacheSize(const size_t Size) noexcept;

    [[nodiscard]] static size_t dedicatedRegionCacheBucketIndex(const size_t Size) noexcept;

    [[nodiscard]] size_t dedicatedShardIndex(const void* Ptr) const noexcept;

    [[nodiscard]] DedicatedAllocationShard &getDedicatedAllocationShard(const void* Ptr) noexcept;

    [[nodiscard]] size_t quarantineShardIndexForCurrentThread() const noexcept;

    [[nodiscard]] QuarantineShard &getQuarantineShardForCurrentThread() noexcept;

    [[nodiscard]] size_t quarantineByteLimitPerShard() const noexcept;

    [[nodiscard]] size_t quarantineEntryLimitPerShard() const noexcept;

    [[nodiscard]] static bool checkedAdd(
        const size_t Left,
        const size_t Right,
        size_t &     Out) noexcept;

    AllocatorConfig Config;
    PageAllocator   PageAllocator;
    CentralPool     CentralPool;
    MemoryEventBus  EventBus;

    std::atomic<std::uint32_t> CurrentFrame              = 0;
    size_t                     ActiveDedicatedShardCount = MemoryFacadeMinShardCount;

    std::array<DedicatedAllocationShard, MaxDedicatedShardCount> DedicatedAllocationShards = {};

    // dedicated 元数据节点池按线程哈希分片，避免大对象分配/释放都争抢一把全局锁.
    std::array<DedicatedNodePoolShard, DedicatedNodePoolShardCount> DedicatedNodePools = {};

    std::array<DedicatedRegionCacheBucket, DedicatedCacheBucketCount> DedicatedRegionCache = {};
    std::atomic<size_t> DedicatedCacheBytes = 0;

    size_t ActiveQuarantineShardCount = MemoryFacadeMinShardCount;
    std::array<QuarantineShard, MaxQuarantineShardCount> QuarantineShards = {};
};
} // namespace infra::mem

#endif //PICTOR_MEMORYALLOCENGINE_HPP
