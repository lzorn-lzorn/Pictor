//
// Created by Lzorn on 2026/9/25.
//

#include <infra/memory/detail/ThreadCache.hpp>

#include <infra/memory/detail/MemoryAllocEngine.hpp>
#include <infra/memory/detail/MemoryBench.hpp>

namespace pictor::infra::impl{
thread_local ThreadCacheRegistry::ThreadLocalSlot ThreadCacheRegistry::Slot = {};

void ThreadCacheRegistry::ensureLinked() noexcept {
}

ThreadCacheRegistry::ThreadLocalSlot::~ThreadLocalSlot() {
    MemoryAllocatorEngine::self().flushQuarantine();
    recycleCurrentCache();
}

ThreadCache::ThreadCache(pictor::infra::impl::CentralPool &CentralPool, const AllocatorConfig &Config)
    : CentralPool(&CentralPool)
  , MaxBytes(Config.ThreadCacheMaxBytes)
  , DeferredBudgetBytes(std::max<size_t>(
                                         1,
                                         Config.ThreadCacheMaxBytes / ThreadCacheDeferredBudgetDivisor))
  , RefillBatch(std::clamp<uint16_t>(Config.RefillBatchSize, 1, ThreadCacheDeferredDrainMaxBatch)) {
    const size_t BytesPerClass = std::max<size_t>(
                                                  ThreadCacheMinBytesPerClass,
                                                  Config.ThreadCacheMaxBytes / NumSizeClasses);

    for (size_t I = 0; I < NumSizeClasses; ++I) {
        const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));

        // @note: 中类预算曲线: 每类目标 = max(MaxBytes/NumClasses, BlockSize*512),
        //        上界 MaxBytes/2. 旧策略下 4KB 类仅 ~74 块、64KB 类仅 ~4 块,
        //        稍大工作集即 100% 回流中央池(锁竞争 + 页表查找);
        //        调大后 4KB 类可本地保留 512 块(2MB)、64KB 类 128 块(8MB),
        //        全局 MaxBytes 仍由 deallocate 的 trim 路径兜底, 不失控.
        const size_t PerClassTarget = std::max<size_t>(
                                                       BytesPerClass,
                                                       std::min<size_t>(BlockSize * 512, Config.ThreadCacheMaxBytes / 2));
        const size_t CountFromBytes = std::max<size_t>(
                                                       ThreadCacheMinObjectsPerClass,
                                                       PerClassTarget / BlockSize);
        const size_t Capped = std::min<size_t>(CountFromBytes, Config.ThreadCacheMaxPerClass);
        FreeLists[I].setMaxCount(static_cast<uint16_t>(Capped));
    }
}

ThreadCacheAllocation ThreadCache::allocate(uint16_t SizeClassIndex, size_t BlockSize) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheAllocate, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses) [[unlikely]] {
        return {};
    }

    FreeList &List = FreeLists[SizeClassIndex];
    if (List.isEmpty()) {
        refillFromDeferred(SizeClassIndex, BlockSize);
    }

    if (!List.isEmpty()) [[likely]] {
        void* Block  = List.pop();
        CurrentBytes -= BlockSize;

        ThreadCacheAllocation Result;
        Result.Block = Block;
        Result.Hit   = true;
        return Result;
    }

    constexpr uint32_t MaxBatch        = ThreadCacheDeferredDrainMaxBatch;
    void*              Batch[MaxBatch] = {};
    const uint32_t     Target          = std::min<uint32_t>(RefillBatch, List.getMaxCount() + 1u);
    const uint32_t     Fetched         = CentralPool->fetchBatch(SizeClassIndex, Batch, Target);
    if (Fetched == 0) {
        return {};
    }

    for (uint32_t I = 1; I < Fetched; ++I) {
        List.push(Batch[I]);
        CurrentBytes += BlockSize;
    }

    ThreadCacheAllocation Result;
    Result.Block       = Batch[0];
    Result.FromCentral = true;
    return Result;
}

void ThreadCache::deallocate(uint16_t SizeClassIndex, size_t BlockSize, void* Ptr) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheDeallocate, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || !Ptr) [[unlikely]] {
        return;
    }

    FreeList &List = FreeLists[SizeClassIndex];
    List.push(Ptr);
    CurrentBytes += BlockSize;

    // freelist 超预算：spill 到 deferred 次级缓冲，避免直接打中央池锁。
    if (List.getCount() > List.getMaxCount() || CurrentBytes > MaxBytes) {
        const uint16_t SpillCount = List.getMaxCount() > 0
                                        ? static_cast<uint16_t>(
                                            std::max<uint32_t>(
                                                ThreadCacheSpillMinCount,
                                                std::min<uint32_t>(
                                                    RefillBatch,
                                                    static_cast<uint32_t>(List.getMaxCount() / 4 + 1))))
                                        : 1;
        spillToDeferred(SizeClassIndex, BlockSize, SpillCount);
    }

    if (DeferredBytes > DeferredBudgetBytes) {
        drainDeferredToCentral(false);
    }

    const size_t TriggerBytes = (MaxBytes * ThreadCacheTrimTriggerNumerator) / ThreadCacheTrimTriggerDenominator;
    if (getTotalRetainedBytes() > TriggerBytes) {
        trimToBudget();
    }
}

void ThreadCache::onIdle() {
    flushAll();
}

uint32_t ThreadCache::prefill(uint16_t SizeClassIndex, uint32_t Count) {
    if (SizeClassIndex >= NumSizeClasses || Count == 0) {
        return 0;
    }

    FreeList &List = FreeLists[SizeClassIndex];
    // 目标为"该类 freelist 至少持有 Target 块": 不得超过该类预算, 否则下一次
    // deallocate 会立刻 trim 掉预填块; 幂等(重复调用不会无限叠加).
    const uint32_t Target   = std::min<uint32_t>(Count, List.getMaxCount());
    const uint32_t Existing = static_cast<uint32_t>(std::min<size_t>(List.getCount(), Target));
    uint32_t       Need     = Target - Existing;
    if (Need == 0) {
        return 0;
    }

    const size_t BlockSize = classIndexToSize(SizeClassIndex);

    // F5 修复: 预填也受全局 MaxBytes 约束, 避免逐类预填后 CurrentBytes 远超
    // ThreadCacheMaxBytes(旧实现只在引擎 warmupThreadCache 外层粗查, 本函数
    // 被直接调用时完全无界).
    if (MaxBytes != 0) {
        const size_t Headroom = CurrentBytes < MaxBytes ? MaxBytes - CurrentBytes : 0;
        const uint32_t Affordable = static_cast<uint32_t>(std::min<size_t>(Need, Headroom / BlockSize));
        Need = Affordable;
        if (Need == 0) {
            return 0;
        }
    }

    void*        Batch[ThreadCacheDeferredDrainMaxBatch] = {};
    uint32_t     Filled = 0;
    while (Filled < Need) {
        const uint32_t Want    = std::min<uint32_t>(Need - Filled, ThreadCacheDeferredDrainMaxBatch);
        const uint32_t Fetched = CentralPool->fetchBatch(SizeClassIndex, Batch, Want);
        if (Fetched == 0) {
            break;
        }

        for (uint32_t I = 0; I < Fetched; ++I) {
            List.push(Batch[I]);
            CurrentBytes += BlockSize;
        }
        Filled += Fetched;
    }

    return Filled;
}

void ThreadCache::flushAll() {
    drainDeferredToCentral(true);

    for (size_t I = 0; I < NumSizeClasses; ++I) {
        const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));
        while (!FreeLists[I].isEmpty()) {
            drainToCentral(static_cast<uint16_t>(I), BlockSize, ThreadCacheDeferredDrainMaxBatch);
        }
    }
}

void ThreadCache::refillFromDeferred(uint16_t SizeClassIndex, size_t BlockSize) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheRefillDeferred, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses) {
        return;
    }

    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    if (Deferred.isEmpty()) {
        return;
    }

    FreeList &     List   = FreeLists[SizeClassIndex];
    const uint32_t Target = std::min<uint32_t>(RefillBatch, List.getMaxCount() + 1u);
    uint16_t       Moved  = 0;
    while (Moved < Target && !Deferred.isEmpty()) {
        void* Block = Deferred.pop();
        DeferredBytes -= BlockSize;
        List.push(Block);
        CurrentBytes += BlockSize;
        ++Moved;
    }
}

void ThreadCache::spillToDeferred(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheSpillDeferred, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0) [[unlikely]] {
        return;
    }

    FreeList &        List     = FreeLists[SizeClassIndex];
    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    uint16_t          Spilled  = 0;
    while (Spilled < RequestedCount && !List.isEmpty()) {
        void* Block  = List.pop();
        CurrentBytes -= BlockSize;
        Deferred.push(Block);
        DeferredBytes += BlockSize;
        ++Spilled;
    }
}

void ThreadCache::drainDeferredClassToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount) {
    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0) [[unlikely]] {
        return;
    }

    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    if (Deferred.isEmpty()) [[unlikely]] {
        return;
    }

    IntrusiveBlockStack Chain;
    uint32_t            Drained = 0;
    while (Drained < RequestedCount && !Deferred.isEmpty()) {
        void* Block = Deferred.pop();
        Chain.push(Block);
        DeferredBytes -= BlockSize;
        ++Drained;
    }

    if (!Chain.isEmpty() && Drained > 0) {
        CentralPool->returnBatch(SizeClassIndex, Chain.getHead(), Drained);
    }
}

void ThreadCache::drainDeferredToCentral(bool ForceAll) {
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::ThreadCacheDrainDeferred);

    if (!ForceAll && DeferredBytes <= DeferredBudgetBytes) {
        return;
    }

    if (ForceAll) {
        for (size_t I = 0; I < NumSizeClasses; ++I) {
            const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));
            while (!DeferredLists[I].isEmpty()) {
                drainDeferredClassToCentral(static_cast<uint16_t>(I), BlockSize, ThreadCacheDeferredDrainMaxBatch);
            }
        }
        return;
    }

    const uint16_t DrainBatch = static_cast<uint16_t>(
        std::max<uint32_t>(ThreadCacheDeferredDrainMinBatch,
                           std::min<uint32_t>(ThreadCacheDeferredDrainMaxBatch, RefillBatch)));
    // M3: 热路径批量上限(8 批) —— 单次 free 不再允许扫过全部 size class
    // 造成毫秒级尾部延迟; 超额部分由 onIdle/flushAll 全量回收, 预算收敛
    // 只是被分摊到多次释放上.
    const uint32_t MaxBatches = static_cast<uint32_t>(ThreadCacheDeferredDrainHotPathMaxBatches);

    for (uint32_t Batch = 0; Batch < MaxBatches && DeferredBytes > DeferredBudgetBytes; ++Batch) {
        bool Drained = false;
        for (size_t Offset = 0; Offset < NumSizeClasses; ++Offset) {
            const size_t Index = (LastDeferredDrainClass + Offset) % NumSizeClasses;
            if (DeferredLists[Index].isEmpty()) {
                continue;
            }

            const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(Index));
            drainDeferredClassToCentral(static_cast<uint16_t>(Index), BlockSize, DrainBatch);
            LastDeferredDrainClass = (Index + 1) % NumSizeClasses;
            Drained                = true;
            break;
        }

        if (!Drained) {
            break;
        }
    }
}

void ThreadCache::drainToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount) {
    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0) [[unlikely]] {
        return;
    }

    FreeList &List = FreeLists[SizeClassIndex];
    IntrusiveBlockStack Chain;
    uint32_t            Drained = 0;

    while (Drained < RequestedCount && !List.isEmpty()) {
        void* Block  = List.pop();
        Chain.push(Block);
        CurrentBytes -= BlockSize;
        ++Drained;
    }

    if (!Chain.isEmpty() && Drained > 0) {
        CentralPool->returnBatch(SizeClassIndex, Chain.getHead(), Drained);
    }
}

void ThreadCache::trimToBudget() {
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::ThreadCacheTrimToBudget);

    if (getTotalRetainedBytes() <= MaxBytes) [[unlikely]] {
        return;
    }

    drainDeferredToCentral(false);

    constexpr uint16_t MinDrainChunk = ThreadCacheTrimMinDrainChunk;
    constexpr uint16_t MaxDrainChunk = ThreadCacheTrimMaxDrainChunk;
    const uint16_t     DrainChunk    = static_cast<uint16_t>(std::max<uint32_t>(1, std::min<uint32_t>(MaxDrainChunk, std::max<uint32_t>(MinDrainChunk, RefillBatch / 2u))));

    const size_t TargetBytes =
        (MaxBytes * ThreadCacheTrimTargetNumerator) /
        ThreadCacheTrimTargetDenominator;
    // M3: 热路径批量上限(4 批 × 8~32 块) —— 与 deferred 排水一致, 单次
    // free 的 trim 工作量有界; 超出预算的部分由 onIdle(帧边界)/flushAll
    // (线程退出)完成, 保留内存不超过触发阈值即渐进收敛.
    const auto MaxBatchesPerPass = static_cast<uint32_t>(
        ThreadCacheTrimHotPathMaxBatches);
    for (uint32_t batch = 0; batch < MaxBatchesPerPass && CurrentBytes > TargetBytes; ++batch) {
        bool Drained = false;
        for (size_t offset = 0; offset < NumSizeClasses; ++offset) {
            const size_t Index = (LastDrainClass + offset) % NumSizeClasses;
            FreeList &   List  = FreeLists[Index];
            if (List.isEmpty() || List.getCount() == 0) {
                continue;
            }

            const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(Index));
            drainToCentral(static_cast<uint16_t>(Index), BlockSize, DrainChunk);
            LastDrainClass = (Index + 1) % NumSizeClasses;
            Drained        = true;
            break;
        }

        if (!Drained) {
            break;
        }
    }
}
}
