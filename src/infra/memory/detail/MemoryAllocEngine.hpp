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
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32) && (defined(__linux__) || defined(__APPLE__))
#include <execinfo.h>
#endif

#include <infra/memory/detail/ThreadCache.hpp>
#include <infra/memory/detail/MemoryBench.hpp>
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
 * @brief dedicated 元数据 map 的节点池: 每槽 64B, 从 BootstrapArena 批量切出
 *        (单调内存, 不归还系统), 让 unordered_map 节点不再走系统堆, 消除
 *        大对象高 churn 时的系统分配器竞争. 槽尺寸 64B 覆盖常见
 *        _Hash_node<pair<uintptr_t, T*>>(约 32B) 并有冗余.
 */
struct DedicatedMapNodePool {
    static constexpr size_t SlotSize      = 64;
    static constexpr size_t SlotsPerChunk = 512;

    SpinLock Mutex;
    void*    FreeList = nullptr;

    [[nodiscard]] void *acquire() noexcept {
        std::lock_guard<SpinLock> Lock(Mutex);
        if (!FreeList) {
            void *Mem = BootstrapArena::self().allocate(SlotSize * SlotsPerChunk, SlotSize);
            if (!Mem) {
                return nullptr;
            }
            auto *Bytes = static_cast<std::byte *>(Mem);
            for (size_t I = 0; I < SlotsPerChunk; ++I) {
                *reinterpret_cast<void **>(Bytes + I * SlotSize) = FreeList;
                FreeList                                          = Bytes + I * SlotSize;
            }
        }
        void *Slot = FreeList;
        FreeList   = *reinterpret_cast<void **>(Slot);
        return Slot;
    }

    void release(void *Ptr) noexcept {
        if (!Ptr) {
            return;
        }
        std::lock_guard<SpinLock> Lock(Mutex);
        *reinterpret_cast<void **>(Ptr) = FreeList;
        FreeList                        = Ptr;
    }
};

[[nodiscard]] DedicatedMapNodePool &getDedicatedMapNodePool() noexcept;

/**
 * @brief dedicated 元数据 unordered_map 的节点分配器(所有实例共享同一节点池).
 */
template<typename Ty>
class DedicatedMapAllocator {
public:
    using value_type = Ty;

    DedicatedMapAllocator() noexcept = default;

    template<typename Other>
    DedicatedMapAllocator(const DedicatedMapAllocator<Other> &) noexcept {
    }

    [[nodiscard]] Ty *allocate(const size_t Count) {
        if (Count != 1) {
            // 桶数组(Count>1): 也走 BootstrapArena(单调, 不归还). 若回退
            // std::allocator, 分配会经过被替换的全局 new(被观测器计账)而
            // 释放却直接系统 free(不计账), 造成统计永久失衡; 且 arena 无
            // 重入问题. 桶数量极小, 单调增长可接受.
            void *Mem = BootstrapArena::self().allocate(
                Count * sizeof(Ty), alignof(Ty));
            if (!Mem) {
                throwBadAllocException();
            }
            return static_cast<Ty *>(Mem);
        }

        void *Slot = getDedicatedMapNodePool().acquire();
        if (!Slot) {
            throwBadAllocException();
        }
        return static_cast<Ty *>(Slot);
    }

    void deallocate(Ty *Ptr, const size_t Count) noexcept {
        if (Count == 1) {
            getDedicatedMapNodePool().release(Ptr);
        }
        // Count != 1: BootstrapArena 单调内存, 不归还.
    }

    template<typename Other>
    [[nodiscard]] bool operator==(const DedicatedMapAllocator<Other> &) const noexcept {
        return true;
    }

    template<typename Other>
    [[nodiscard]] bool operator!=(const DedicatedMapAllocator<Other> &) const noexcept {
        return false;
    }
};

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

    [[nodiscard]] static MemoryAllocatorEngine &self();

    static void configureBeforeFirstUse(const AllocatorConfig &InConfig);

    [[nodiscard]] void *allocate(const AllocationDescriptor &Descriptor);

    void deallocate(void* Ptr, const AllocationDescriptor &Descriptor) noexcept;

    template<AllocationLifetime Lifetime>
    [[nodiscard]] void *allocateWithLifetime(const AllocationDescriptor &Descriptor) {
        INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::EngineAllocate);

        if (Descriptor.Size == 0) [[unlikely]] {
            return getZeroSizeAllocationPointer();
        }

        // 事件发射重入防护: 观察者回调内发生的嵌套分配不再广播事件,
        // 也恢复走 turbo 快路径, 杜绝观察者自递归.
        const bool HasObservers = EventBus.hasObservers() && MemoryEventEmitDepth == 0;

        // Turbo 直通快路径: Release 构建(无守卫/UAF), 无观察者, 对齐 ≤ 16,
        // 小对象, 非 Persistent 时, 完全绕过管线(Context 构造/校验/布局/
        // 事件广播), 直接走线程缓存 —— 与 malloc 的 lookaside 快路径同量级.
        // 守卫关闭时 HeaderSize/UserOffset 均为 0, 用户指针即块指针.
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

        // 事件发射重入防护(同分配侧).
        const bool HasObservers = EventBus.hasObservers() && MemoryEventEmitDepth == 0;

        // —— Turbo 直通快路径(与分配侧对称, 但【不再信任调用方尺寸】):
        //    仍经页表反查真实 span 定 class(2 次 acquire load, 无锁),
        //    杜绝调用方错尺寸导致的跨类 freelist 污染(堆破坏)与静默泄漏.
        if constexpr (!MemoryCompileEnableDebugGuards && !MemoryCompileEnableUseAfterFreeDetection) {
            if (!HasObservers &&
                Lifetime != AllocationLifetime::Persistent &&
                isPowerOfTwo(Descriptor.Alignment) &&
                Descriptor.Alignment <= SmallBlockAlignment) [[likely]] {
                const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Ptr);
                if (Probe.Valid) {
                    ThreadCacheRegistry::self().deallocate(
                                                           Probe.SizeClassIndex,
                                                           Probe.BlockSize,
                                                           Probe.RawPtr);
                    return;
                }
                // 不在任何小对象 span: 回退完整管线走 dedicated 表反查
                // (可能是大对象/高对齐块被传了错误的小尺寸).
            }
        }

        AllocationContext Context;
        Context.Descriptor      = Descriptor;
        Context.Runtime.UserPtr = static_cast<std::byte *>(Ptr);

        prepareContext(Context, HasObservers);

        // —— 统一归属判定(调试与发布一致): 一律经页表反查真实 span ——
        //    不再存在"按调用方尺寸直接释放"的信任面, 且小对象块不依赖
        //    调用方描述符即可正确释放(错尺寸/错对齐都不泄漏, 不污染):
        //      * 命中: 按真实 class/块地址释放;
        //      * 未命中: 校验描述符后尝试 dedicated 表按指针反查;
        //      * 都失败: 判定为无效指针, 发 ValidationError 并丢弃.
        const CentralPool::BlockProbe Probe = CentralPool.probeBlock(Context.Runtime.UserPtr);
        if (Probe.Valid) {
            // LayoutWasCorrected 按"调用方声明尺寸推导的 class"(镜像
            // buildLayout 的守卫/对齐语义)判定: 与真实 class 一致时走常规
            // quarantine(UAF 检测), 失配时才绕过(该类场景 header 可能已被
            // 错误尺寸的守卫写入污染). 注意不可与未构建的
            // Layout.SizeClassIndex 比较 — probe 先行时它恒为
            // InvalidSizeClass, 会把全部释放都判为失配而绕过 quarantine.
            const std::uint16_t CallerClass = callerClassIndexFor(Context.Descriptor);
            Context.Layout.LayoutWasCorrected =
                CallerClass == InvalidSizeClass ||
                Probe.SizeClassIndex != CallerClass;
            Context.Layout.IsSmallAllocation = true;
            applyProbeToLayout(Context, Probe);

            // 调试守卫: 以 header 记录的真实请求尺寸/守卫布局回填描述符与
            // 布局(守卫字段此时尚未经 buildLayout 填充, 必须恢复, 否则前后
            // 守卫校验会被静默跳过), 消除"调用方尺寸与 header 不符"导致的
            // 假 GuardCorruption 与假 UAF(poison 范围与扫描范围一致).
            if constexpr (MemoryCompileEnableDebugGuards) {
                applyHeaderSizeToContext(Context, Probe);

                // M1: 二次释放拒绝. destroyLayout 会在每次成功释放时把
                // header Magic 置零, 因此"仍落在存活 span 内但 Magic 已失效"
                // 的块只可能是已释放块(或 header 被破坏的块). 继续归还会把
                // 同一地址再次压入 freelist, 之后被两次分发造成堆破坏.
                // 拒绝(广播 DoubleFree 事件)而不是再次归还.
                // @note Release 构建无 header 元数据, 无法检测 double-free,
                //       与主流分配器一致(见 callerClassIndexFor 附近语义).
                const auto *Header = reinterpret_cast<const DebugHeader *>(Probe.RawPtr);
                if (Header->Magic != DebugHeaderMagic) {
                    emitDoubleFreeEvent(Context);
                    return;
                }
            }
        }
        else {
            // 指针不在任何存活小对象 span 中: 可能是大对象/高对齐分配,
            // 而调用方传入了小对象尺寸 — 回退 dedicated 表查找.
            if (!validateRequest(Context)) {
                emitValidationFailure(Context);
                return;
            }

            if (!buildLayout(Context)) {
                emitValidationFailure(Context);
                return;
            }

            if (releaseDedicatedBlock(Context)) {
                emitDeallocationEvent(Context);
                return;
            }

            emitValidationFailure(Context);
            return;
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

    static void applyHeaderSizeToContext(AllocationContext &Context, const CentralPool::BlockProbe &Probe) noexcept;

    [[nodiscard]] static std::uint16_t callerClassIndexFor(const AllocationDescriptor &Descriptor) noexcept;

    MemoryEventBus &getEventBus() noexcept;

    [[nodiscard]] uint32_t getCurrentFrame() const noexcept;

    void setCurrentFrame(const uint32_t Frame) noexcept;

    void onThreadExit() noexcept;

    [[nodiscard]] size_t prewarm(const std::vector<MemoryPrewarmRequest> &Requests);

    void flushDeferredFrees() noexcept;

    /**
     * @brief 排空当前线程的 quarantine 分片(显式冲刷 + 线程退出兜底).
     * @note 仅作用于当前线程哈希命中的分片; ThreadCache 的 TLS 槽析构在
     *       线程死亡时调用本函数, 避免"线程退出未调用 onThreadExit()"时
     *       该分片的滞留条目被永久钉住(有界泄漏).
     */
    void flushQuarantine() noexcept;

    [[nodiscard]] RuntimeStats getRuntimeStats() noexcept;

    /**
     * @brief 无尺寸释放: 经页表反查真实 class, 未命中时经 dedicated 表按指针
     *        反查(供全局 operator delete 等无尺寸释放入口使用).
     * @param Ptr void*  待释放指针(可为 nullptr, 安全 no-op).
     */
    void deallocateUnknown(void* Ptr) noexcept;

    /**
     * @brief realloc 原地路径通知: 把调试守卫头中的请求尺寸同步为新尺寸并
     *        重写后置守卫(守卫关闭时为空操作), 消除按新尺寸释放时的假
     *        GuardCorruption / 假 UseAfterFree.
     * @param Ptr void*   原地返回的用户指针.
     * @param NewSize size_t 新的请求尺寸.
     */
    void notifyInPlaceRealloc(void* Ptr, const size_t NewSize) noexcept;

    /**
     * @brief realloc 源指针校验(H2): 确认 Ptr 确属本分配器且(守卫构建下)
     *        调用方声明的 OldSize 不超出分配时记录的真实请求尺寸.
     * @param Ptr void*  待重分配的旧指针(可为零尺寸哨兵).
     * @param OldSize size_t  调用方声明的旧尺寸.
     * @usage AllocatorFacade::reallocate 在快/慢路径之前调用: 野指针, 已释放
     *        指针或虚报的旧尺寸一律返回 false(失败关闭), 杜绝"原地返回
     *        悬空指针"与"memcpy 越界读旧块".
     * @return bool  指针归属可确认且旧尺寸可信时为 true.
     * @note Release 构建无 header 元数据, 只能校验归属无法校验尺寸;
     *       零尺寸哨兵与 nullptr 视为已知(仅 0 字节拷贝语义).
     */
    [[nodiscard]] bool validateReallocSource(void* Ptr, const size_t OldSize) noexcept;

    /**
     * @brief malloc_usable_size 语义: 返回指针自用户地址起【连续且可安全
     *        写入】的容量(守卫感知).
     * @param Ptr void*  由本分配器分配的指针.
     * @usage
     *     - 供 EngineAllocator::allocate_at_least / 诊断代码查询真实容量;
     *       Release 构建无守卫, 小对象返回整个 size class 容量(整数倍
     *       rounding), dedicated 返回区域剩余容量; 调试守卫构建下必须
     *       以 header/record 记录的请求尺寸为界 —— 类内后置守卫位于
     *       用户区之后, 超出请求尺寸的"连续可用区"会越过守卫字节,
     *       谎报将造成容器写穿守卫 → 假 GuardCorruption.
     *     - 未知指针/已释放块返回 0.
     * @return size_t  可用字节数(0 表示不属于本分配器或不可用).
     */
    [[nodiscard]] size_t getAllocationUsableSize(void* Ptr) noexcept;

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
        uint32_t      FrameIndex     = 0;
        uint32_t      ResourceId     = 0;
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
        // 节点经 DedicatedMapAllocator 从 BootstrapArena 批量切出, 不再走
        // 系统堆(消除高 churn 时系统分配器竞争); 槽位耗尽时回退系统堆.
        std::unordered_map<
            uintptr_t,
            DedicatedAllocationNode *,
            std::hash<uintptr_t>,
            std::equal_to<uintptr_t>,
            DedicatedMapAllocator<std::pair<const uintptr_t, DedicatedAllocationNode *>>> Allocations;
        std::atomic<size_t> ActiveCount = 0; // 供统计免锁读取(emplace/erase 时维护)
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
                void*          Block   = nullptr;
                const uint32_t Fetched = CentralPool.fetchBatch(Context.Layout.SizeClassIndex, &Block, 1);

                if (Fetched == 0 || !Block) {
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
                const ThreadCacheAllocation Decision = Cache.allocate(Context.Layout.SizeClassIndex, Context.Layout.BlockSize);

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

        // 对齐偏移计算: 若命中的缓存区域装不下(防御路径 — acquireDedicatedRegion
        // 已按 Bytes 校验, 但超对齐请求的实际需求随区域基址变化), 释放后跳过
        // 缓存重新预留精确尺寸, 而不是以 value_too_large 直接失败.
        size_t     UserOffset  = 0;
        uintptr_t  UserAddress = 0;
        for (;;) {
            const uintptr_t RawAddress     = reinterpret_cast<uintptr_t>(Region.Base);
            const uintptr_t MinUserAddress = RawAddress + Context.Layout.HeaderSize + Context.Layout.FrontGuard;
            UserAddress                    = alignup(MinUserAddress, Context.Descriptor.Alignment);
            UserOffset                     = static_cast<size_t>(UserAddress - RawAddress);

            size_t RequiredTail = 0;
            if (!checkedAdd(UserOffset, Context.Descriptor.Size, RequiredTail) ||
                !checkedAdd(RequiredTail, Context.Layout.BackGuard, RequiredTail)) {
                VirtualMemory::release(Region);
                Context.Result.ErrorCode = std::make_error_code(std::errc::value_too_large);
                return false;
            }

            if (RequiredTail <= Region.ReservedSize) {
                break;
            }

            // 缓存区域过小: 归还并按实际需求重新预留(绕过缓存).
            VirtualMemory::release(Region);
            Region = VirtualMemory::reserveAndCommit(
                alignup(RequiredTail, PageAllocator.getPageSize()),
                Config.EnableHugePage,
                Config.PreferredNumaNode);
            if (!Region.isValid()) {
                Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                return false;
            }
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
            DedicatedAllocationShard &Shard = getDedicatedAllocationShard(Context.Runtime.UserPtr);

            std::lock_guard Lock(Shard.Mutex);
            const uint64_t  Key            = dedicatedAllocationKey(Context.Runtime.UserPtr);
            if (const auto [It, Inserted] = Shard.Allocations.emplace(Key, Node); !Inserted) {
                releaseDedicatedAllocationNode(Node);
                VirtualMemory::release(Region);
                Context.Result.ErrorCode = std::make_error_code(std::errc::not_enough_memory);
                return false;
            }
            Shard.ActiveCount.fetch_add(1, std::memory_order_relaxed);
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

        // 先计费后入队: 保证并发强排(drain)看到队列元素时其字节已入账,
        // 消除 pop 侧 fetch_sub 与 push 侧 fetch_add 的竞态(旧顺序下强排
        // 可能先 pop 导致 Bytes 瞬时下溢回绕, 误触发过量 drain).
        Shard.Bytes.fetch_add(Entry.BlockSize, std::memory_order_relaxed);

        if (!Shard.Entries.tryPush(Entry)) {
            const auto Popped = Shard.Entries.tryPop();
            if (Popped) {
                const SmallBlockQuarantineEntry Evicted = *Popped;
                Shard.Bytes.fetch_sub(Evicted.BlockSize, std::memory_order_relaxed);
                releaseSingleQuarantineEntry(Evicted);
            }

            if (!Shard.Entries.tryPush(Entry)) {
                // 两次入队都失败: 回滚自身计费后直接释放.
                Shard.Bytes.fetch_sub(Entry.BlockSize, std::memory_order_relaxed);
                releaseSmallBlock<Lifetime>(
                                            Entry.SizeClassIndex,
                                            Entry.BlockSize,
                                            Entry.RawPtr);
                return;
            }
        }

        if constexpr (!MemoryCompileQuarantineReleaseOnlyOnFlush) {
            drainQuarantineShard(Shard, false);
        }
    }

    void drainQuarantineShard(QuarantineShard &Shard, const bool ForceAll);

    void releaseSingleQuarantineEntry(const SmallBlockQuarantineEntry &Entry);

    [[nodiscard]] bool isQuarantinePatternIntact(const SmallBlockQuarantineEntry &Entry) const noexcept;

    template<AllocationLifetime Lifetime>
    [[nodiscard]] VirtualRegion acquireDedicatedRegion(const size_t Bytes) {
        // Default/Transient 均复用 region cache(大对象 churn 时省下
        // reserve+commit/release 成对 syscall); Persistent 语义为长生命周期,
        // 不参与缓存.
        if constexpr (Lifetime == AllocationLifetime::Transient || Lifetime == AllocationLifetime::Default) {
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
                        if (Bucket.Count == 0) {
                            DedicatedCacheActiveBuckets.fetch_sub(1, std::memory_order_relaxed);
                        }

                        // 同规格桶内可能缓存了比本次请求小的区域(归一化按 2 的幂
                        // 分桶): 过小的区域直接归还系统并继续找, 绝不返回
                        // 装不下的区域(否则分配路径会以 value_too_large 失败).
                        if (Region.ReservedSize < Bytes) {
                            VirtualMemory::release(Region);
                            continue;
                        }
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

    /** @brief 广播 DoubleFree 事件(二次释放被拒绝时, 见 deallocateWithLifetime). */
    void emitDoubleFreeEvent(AllocationContext &Context) noexcept;

    [[nodiscard]] uint32_t captureStackId() const noexcept;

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

    std::atomic<uint32_t> CurrentFrame              = 0;
    size_t                     ActiveDedicatedShardCount = MemoryFacadeMinShardCount;

    std::array<DedicatedAllocationShard, MaxDedicatedShardCount> DedicatedAllocationShards = {};

    // dedicated 元数据节点池按线程哈希分片，避免大对象分配/释放都争抢一把全局锁.
    std::array<DedicatedNodePoolShard, DedicatedNodePoolShardCount> DedicatedNodePools = {};

    std::array<DedicatedRegionCacheBucket, DedicatedCacheBucketCount> DedicatedRegionCache = {};
    std::atomic<size_t> DedicatedCacheBytes        = 0;
    std::atomic<size_t> DedicatedCacheActiveBuckets = 0; // 活跃(Count>0)桶数, 免锁统计

    size_t ActiveQuarantineShardCount = MemoryFacadeMinShardCount;
    std::array<QuarantineShard, MaxQuarantineShardCount> QuarantineShards = {};
};
} // namespace infra::mem

#endif //PICTOR_MEMORYALLOCENGINE_HPP
