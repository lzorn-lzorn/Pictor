
#ifndef INFRA_THREADCACHE_H
#define INFRA_THREADCACHE_H

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <unordered_set>

#include <infra/memory/detail/CentralPool.hpp>
#include <infra/memory/detail/FreeList.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>

namespace pictor::infra::impl{
inline constexpr size_t   ThreadCacheMinBytesPerClass       = 256; // 每个 size-class 的最小预算字节数，避免小类被饿死.
inline constexpr size_t   ThreadCacheMinObjectsPerClass     = 8;   // 每个 size-class 的最小对象数.
inline constexpr uint16_t ThreadCacheSpillMinCount          = 2;   // spill 到 deferred 的最小批量.
inline constexpr uint16_t ThreadCacheTrimMinDrainChunk      = 8;   // trim 时每次 drain 的最小块数.
inline constexpr uint16_t ThreadCacheTrimMaxDrainChunk      = 32;  // trim 时每次 drain 的最大块数.
inline constexpr size_t   ThreadCacheTrimTriggerNumerator   = 5;   // 触发 trim 的阈值倍率：MaxBytes * 5 / 4（即超 25%）.
inline constexpr size_t   ThreadCacheTrimTriggerDenominator = 4;
inline constexpr size_t   ThreadCacheTrimTargetNumerator    = 9; // 非强制 trim 的回落目标：MaxBytes * 9 / 8（即超 12.5% 即继续回收）.
inline constexpr size_t   ThreadCacheTrimTargetDenominator  = 8;
inline constexpr uint32_t ThreadCacheTrimMaxBatchesFactor   = 2;   // 单次 trim 最多执行的批次数因子：NumSizeClasses * Factor.
inline constexpr uint16_t ThreadCacheDeferredDrainMinBatch  = 16;  // DeferredList 单次向 central 回流的最小批量.
inline constexpr uint16_t ThreadCacheDeferredDrainMaxBatch  = 128; // DeferredList 单次向 central 回流的最大批量.
inline constexpr size_t   ThreadCacheDeferredBudgetDivisor  = 2;   // Deferred 总预算占 ThreadCache 总预算的分母（1/2）.
// M3: 释放热路径的排水/trim 批次数上限 —— 单次 free 不再允许扫过全部
// size class(旧上限 112 批, 最坏可放大到毫秒级延迟尖峰); 超额部分由
// onIdle(帧边界)/flushAll(线程退出)全量回收, 预算最终仍收敛.
inline constexpr uint16_t ThreadCacheDeferredDrainHotPathMaxBatches = 8;
inline constexpr uint16_t ThreadCacheTrimHotPathMaxBatches          = 4;

// 线程私有的次级溢出缓冲：freelist 超预算时先 spill 到这里，
// 避免每次溢出都直接打中央池锁. 类型即无计数的 IntrusiveBlockStack
// (using DeferredFreeList = IntrusiveBlockStack, 见 detail/FreeList.hpp).

struct ThreadCacheAllocation {
    void* Block       = nullptr;
    bool  Hit         = false;
    bool  FromCentral = false;
};

/**
 * @brief 线程私有缓存：命中时零共享竞争.
 * @note 释放路径始终先放入本线程 freelist（无共享查询），超预算时 spill 到
 *       deferred 次级缓冲，最后才按批量回流中央池.跨 shard 的块由
 *       CentralPool::returnBatch 按 span 分组回收到所属 shard.
 */
class ThreadCache {
public:
    explicit ThreadCache(CentralPool &CentralPool, const AllocatorConfig &Config);

    ThreadCache(const ThreadCache &) = delete;

    ThreadCache &operator=(const ThreadCache &) = delete;

    [[nodiscard]] ThreadCacheAllocation allocate(uint16_t SizeClassIndex, size_t BlockSize);

    void deallocate(uint16_t SizeClassIndex, size_t BlockSize, void* Ptr);

    void onIdle();

    void flushAll();

    /**
     * @brief 预热: 直接从中央池取块并全部压入本 size class 的 freelist.
     * @param SizeClassIndex  uint16_t  目标 size-class 索引.
     * @param Count           uint32_t  期望预填块数(受该类 MaxCount 截断).
     * @usage 启动阶段由 warmup() 调用, 使首次分配即命中线程缓存.
     * @return uint32_t  实际预填的块数.
     */
    [[nodiscard]] uint32_t prefill(uint16_t SizeClassIndex, uint32_t Count);

    [[nodiscard]] size_t getCurrentBytes() const noexcept {
        return CurrentBytes;
    }

    [[nodiscard]] size_t getDeferredBytes() const noexcept {
        return DeferredBytes;
    }

    [[nodiscard]] CentralPool *getCentralPool() const noexcept {
        return CentralPool;
    }

    /**
     * @brief H2 堆一致性校验: 逐 size class 校验 freelist/deferred 链(环/重复/
     *        悬挂)与字节计数闭合(CurrentBytes/DeferredBytes == Σ块尺寸).
     * @param ProbeFn bool(const void*)  指针归属校验(引擎提供 probeBlock 语义,
     *        校验期间不产生引擎堆分配).
     * @note 只在 quiescent 点调用(单线程/已冲刷); 链上每步先 Probe 再解引用.
     */
    template<typename ProbeFn>
    void checkIntegrity(HeapIntegrityReport &Report, ProbeFn &&Probe) const {
        using SeenSet = std::unordered_set<
            void *, std::hash<void *>, std::equal_to<void *>,
            ObserverAllocator<void *, EMetadataCategory::TrackerActive>>;

        SeenSet Seen;
        constexpr size_t MaxDeferredSteps = 1u << 20;

        // ---- FreeLists: 链长 == Count, 每块归属合法且无重复 ----
        for (uint16_t I = 0; I < NumSizeClasses; ++I) {
            const FreeList &List       = FreeLists[I];
            const size_t    BlockSize  = classIndexToSize(I);
            void*           Node       = List.getHead();
            size_t          Steps      = 0;
            bool            Broken     = false;

            Seen.clear();
            while (Node) {
                if (++Steps > static_cast<size_t>(List.getMaxCount()) + 1) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache freelist exceeds capacity (cycle?)");
                    Broken = true;
                    break;
                }
                if (!Probe(Node)) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache freelist link escapes heap");
                    Broken = true;
                    break;
                }
                if (!Seen.insert(Node).second) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache freelist duplicate block");
                    Broken = true;
                    break;
                }
                Node = obfuscateBlockLink(Node, *reinterpret_cast<void *const *>(Node));
            }
            if (!Broken && Steps != List.getCount()) {
                Report.addIssue(EHeapIssueKind::ThreadCache,
                                reinterpret_cast<uintptr_t>(List.getHead()), BlockSize,
                                "thread cache freelist count mismatch");
            }
        }

        // ---- DeferredLists: 链合法 + 字节求和 ----
        size_t DeferredSum = 0;
        for (uint16_t I = 0; I < NumSizeClasses; ++I) {
            const IntrusiveBlockStack &List      = DeferredLists[I];
            const size_t               BlockSize = classIndexToSize(I);
            void*                      Node      = List.getHead();
            size_t                     Steps     = 0;

            Seen.clear();
            while (Node) {
                if (++Steps > MaxDeferredSteps) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache deferred chain exceeds bound (cycle?)");
                    break;
                }
                if (!Probe(Node)) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache deferred link escapes heap");
                    break;
                }
                if (!Seen.insert(Node).second) {
                    Report.addIssue(EHeapIssueKind::ThreadCache,
                                    reinterpret_cast<uintptr_t>(Node), BlockSize,
                                    "thread cache deferred duplicate block");
                    break;
                }
                DeferredSum += BlockSize;
                Node = obfuscateBlockLink(Node, *reinterpret_cast<void *const *>(Node));
            }
        }
        if (DeferredSum != DeferredBytes) {
            Report.addIssue(EHeapIssueKind::ThreadCache, 0, DeferredSum,
                            "thread cache deferred byte accounting mismatch");
        }

        // ---- CurrentBytes: Σ(链长 × 块尺寸) ----
        size_t CurrentSum = 0;
        for (uint16_t I = 0; I < NumSizeClasses; ++I) {
            CurrentSum += FreeLists[I].getCount() * classIndexToSize(I);
        }
        if (CurrentSum != CurrentBytes) {
            Report.addIssue(EHeapIssueKind::ThreadCache, 0, CurrentSum,
                            "thread cache current byte accounting mismatch");
        }
    }

    // 回收链表指针：线程退出后缓存对象由 ThreadCacheRegistry 串成
    // 全局空闲链, 供后续线程复用（避免每线程一次全局 new/delete）.
    ThreadCache* RecycleNext = nullptr;

private:
    [[nodiscard]] size_t getTotalRetainedBytes() const noexcept {
        return CurrentBytes + DeferredBytes;
    }

    void refillFromDeferred(uint16_t SizeClassIndex, size_t BlockSize);

    void spillToDeferred(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount);

    void drainDeferredClassToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount);

    void drainDeferredToCentral(bool ForceAll);

    void drainToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount);

    void trimToBudget();

    CentralPool*                                 CentralPool            = nullptr;
    std::array<FreeList, NumSizeClasses>         FreeLists              = {};
    std::array<DeferredFreeList, NumSizeClasses> DeferredLists          = {};
    size_t                                       CurrentBytes           = 0;
    size_t                                       DeferredBytes          = 0;
    size_t                                       MaxBytes               = 0;
    size_t                                       DeferredBudgetBytes    = 0;
    uint16_t                                     RefillBatch            = 0;
    size_t                                       LastDrainClass         = 0;
    size_t                                       LastDeferredDrainClass = 0;
};

class ThreadCacheRegistry {
public:
    /**
     * @brief 绑定进程级中央组件，用于 TLS 缓存创建.
     * @param CentralPool  CentralPool&           共享的中央池实例.
     * @param Config       const AllocatorConfig&  运行时分配器配置.
     */
    static void bind(CentralPool &CentralPool, const AllocatorConfig &Config) {
        CentralPoolRef.store(&CentralPool, std::memory_order_release);
        ConfigRef.store(&Config, std::memory_order_release);
    }

    /**
     * @brief 获取当前线程的线程本地缓存实例.
     * @usage 热分配路径应调用一次，然后保留本地引用.
     */
    [[nodiscard]] static ThreadCache &self() {
        // 热路径: 缓存已存在时仅一次 TLS 读, 零原子开销
        // (绑定指针的 acquire load 只在冷路径创建缓存时需要).
        if (ThreadCache* Cache = Slot.Cache) [[likely]] {
            return *Cache;
        }

        CentralPool*           CentralPool = CentralPoolRef.load(std::memory_order_acquire);
        const AllocatorConfig* Config      = ConfigRef.load(std::memory_order_acquire);
        assert(CentralPool && "ThreadCacheRegistry is not bound to a CentralPool");
        assert(Config && "ThreadCacheRegistry is not bound to an AllocatorConfig");

        // 优先复用线程退出时回收的缓存对象
        {
            std::lock_guard Lock(recycleLock());
            if (RecycleList) {
                ThreadCache* Reused = RecycleList;
                RecycleList        = Reused->RecycleNext;
                Reused->RecycleNext = nullptr;
                // F6 修复: 回收对象若绑定的是旧 CentralPool/Config(二次 bind 场景),
                // 就地重建为当前绑定, 否则会继续操作已失效的旧中央池.
                if (Reused->getCentralPool() != CentralPool) {
                    Reused->~ThreadCache();
                    new (Reused) ThreadCache(*CentralPool, *Config);
                }
                Slot.Cache = Reused;
            }
        }

        if (!Slot.Cache) {
            // 自举安全: 缓存对象来自元数据预算(不走全局 operator new)。
            // 全局 new 被本模块覆盖后, 若仍用 new 创建缓存将形成
            // "创建线程缓存 → 分配器 → 创建线程缓存"的无限递归.
            void* Mem = MetadataBudget::self().acquire(EMetadataCategory::ThreadCache, sizeof(ThreadCache), alignof(ThreadCache));
            if (!Mem) {
                assert(false && "MetadataBudget exhausted while creating ThreadCache");
                std::abort();
            }
            Slot.Cache = new (Mem) ThreadCache(*CentralPool, *Config);
        }

        return *Slot.Cache;
    }

    /**
     * @brief 返回当前线程缓存(不创建), 供诊断/统计封装使用.
     * @usage 统计路径零副作用地读取当前线程缓存的保留字节数.
     * @return ThreadCache*  当前线程缓存; 尚未创建时为 nullptr.
     */
    [[nodiscard]] static ThreadCache *tryGet() noexcept {
        return Slot.Cache;
    }

    /**
     * @brief 显式冲刷当前线程缓存并放入回收链表.
     */
    static void onThreadExit() {
        recycleCurrentCache();
    }

    static void onThreadIdle() {
        if (Slot.Cache) {
            Slot.Cache->onIdle();
        }
    }

    /**
     * @brief 链接锚点: Slot 的 TLS 定义位于 ThreadCache.cpp, 静态库链接时
     *        若没有强引用, 该对象文件不会被拉入, 头文件内联函数对 Slot 的
     *        TLS 访问器引用将悬空(崩溃). 引擎构造时调用本函数强制链接.
     */
    static void ensureLinked() noexcept;

private:
    static void recycleCurrentCache() noexcept {
        if (!Slot.Cache) {
            return;
        }

        Slot.Cache->flushAll();
        std::lock_guard Lock(recycleLock());
        Slot.Cache->RecycleNext = RecycleList;
        RecycleList             = Slot.Cache;
        Slot.Cache              = nullptr;
    }

    struct ThreadLocalSlot {
        ThreadCache* Cache = nullptr;
        
        ~ThreadLocalSlot();
    };

    static std::atomic<CentralPool *>           CentralPoolRef;
    static std::atomic<const AllocatorConfig *> ConfigRef;
    static ThreadCache*                         RecycleList;
    // F2: 回收锁经"永不析构"的 placement-new 存储提供 —— detached 线程在静态
    // 析构期退出时 TLS 析构器仍会触达它, 若为普通内联 static SpinLock 则可能
    // 已析构(pthread_spin_destroy), 造成 UAF.
    static SpinLock &recycleLock() noexcept;
    static thread_local ThreadLocalSlot         Slot;
};

inline std::atomic<CentralPool *>           ThreadCacheRegistry::CentralPoolRef = nullptr;
inline std::atomic<const AllocatorConfig *> ThreadCacheRegistry::ConfigRef      = nullptr;
inline ThreadCache*                         ThreadCacheRegistry::RecycleList    = nullptr;

inline SpinLock &ThreadCacheRegistry::recycleLock() noexcept {
    alignas(SpinLock) static unsigned char Storage[sizeof(SpinLock)];
    static SpinLock* Lock = new (Storage) SpinLock();
    return *Lock;
}
} // namespace pictor::infra::impl


#endif //INFRA_THREADCACHE_H
