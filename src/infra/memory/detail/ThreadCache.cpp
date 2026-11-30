//
// Created by Lzorn on 2026/9/25.
//

#include <infra/memory/detail/ThreadCache.hpp>

#include <infra/memory/detail/MemoryAllocEngine.hpp>
#include <infra/memory/detail/MemoryBench.hpp>

namespace infra::mem
{

thread_local ThreadCacheRegistry::ThreadLocalSlot ThreadCacheRegistry::Slot = {};

void ThreadCacheRegistry::ensureLinked() noexcept {
}

ThreadCacheRegistry::ThreadLocalSlot::~ThreadLocalSlot() {
    // M2: 线程死亡兜底 —— 先排空本线程 quarantine 分片再回收缓存对象.
    // 仅显式调用 onThreadExit() 才能排空 quarantine; 普通线程结束(如
    // std::thread 直接返回、线程池线程复用前的裸退出)不会经过该入口,
    // 而 quarantine 分片按线程哈希绑定, 若无其他线程共享同一分片, 滞留
    // 条目会被永久钉住(有界泄漏). 在 TLS 析构里兜底后该窗口被关闭.
    // @note 析构期访问的其它 thread_local(线程哈希等)均为平凡可析构类型,
    //       其存储在线程完全退出前保持有效; 引擎单例为进程级静态存储,
    //       不受 TLS 析构顺序影响.
    MemoryAllocatorEngine::Self().flushQuarantine();
    recycleCurrentCache();
}

ThreadCache::ThreadCache(infra::mem::CentralPool &CentralPool, const AllocatorConfig &Config)
    : CentralPool(&CentralPool),
      MaxBytes(Config.ThreadCacheMaxBytes),
      DeferredBudgetBytes(std::max<size_t>(
          1,
          Config.ThreadCacheMaxBytes / ThreadCacheDeferredBudgetDivisor)),
      RefillBatch(Config.RefillBatchSize)
{
    const size_t BytesPerClass = std::max<size_t>(
        ThreadCacheMinBytesPerClass,
        Config.ThreadCacheMaxBytes / NumSizeClasses);

    for (size_t I = 0; I < NumSizeClasses; ++I)
    {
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

ThreadCacheAllocation ThreadCache::allocate(uint16_t SizeClassIndex, size_t BlockSize)
{
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheAllocate, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses) [[unlikely]]
    {
        return {};
    }

    FreeList &List = FreeLists[SizeClassIndex];
    if (List.isEmpty())
    {
        refillFromDeferred(SizeClassIndex, BlockSize);
    }

    if (!List.isEmpty()) [[likely]]
    {
        void *Block  = List.pop();
        CurrentBytes -= BlockSize;

        ThreadCacheAllocation Result;
        Result.Block = Block;
        Result.Hit   = true;
        return Result;
    }

    constexpr uint32_t MaxBatch = 128;
    void *Batch[MaxBatch]{};
    MemSpan *FetchedSpanHint = nullptr;
    const uint32_t Target    = std::min<uint32_t>(RefillBatch, MaxBatch);
    const uint32_t Fetched   = CentralPool->fetchBatch(SizeClassIndex, Batch, Target, &FetchedSpanHint);
    if (Fetched == 0)
    {
        return {};
    }

    if (FetchedSpanHint)
    {
        List.setSpanHint(FetchedSpanHint);
    }

    for (uint32_t I = 1; I < Fetched; ++I)
    {
        List.push(Batch[I]);
        CurrentBytes += BlockSize;
    }

    ThreadCacheAllocation Result;
    Result.Block       = Batch[0];
    Result.FromCentral = true;
    return Result;
}

void ThreadCache::deallocate(uint16_t SizeClassIndex, size_t BlockSize, void *Ptr)
{
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheDeallocate, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || !Ptr)
    {
        return;
    }

    FreeList &List = FreeLists[SizeClassIndex];
    List.push(Ptr);
    CurrentBytes += BlockSize;

    // freelist 超预算：spill 到 deferred 次级缓冲，避免直接打中央池锁。
    if (List.getCount() > List.getMaxCount() || CurrentBytes > MaxBytes)
    {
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

    if (DeferredBytes > DeferredBudgetBytes)
    {
        drainDeferredToCentral(false);
    }

    const size_t TriggerBytes =
        (MaxBytes * ThreadCacheTrimTriggerNumerator) /
        ThreadCacheTrimTriggerDenominator;
    if (getTotalRetainedBytes() > TriggerBytes)
    {
        trimToBudget(false);
    }
}

void ThreadCache::onIdle()
{
    drainDeferredToCentral(true);
    trimToBudget(true);
}

void ThreadCache::flushAll()
{
    drainDeferredToCentral(true);

    for (size_t I = 0; I < NumSizeClasses; ++I)
    {
        const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));
        drainToCentral(
            static_cast<uint16_t>(I),
            BlockSize,
            FreeLists[I].getCount(),
            FreeLists[I].getSpanHint());
    }
}

void ThreadCache::refillFromDeferred(uint16_t SizeClassIndex, size_t BlockSize)
{
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheRefillDeferred, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses)
    {
        return;
    }

    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    if (!Deferred.Head)
    {
        return;
    }

    FreeList &List        = FreeLists[SizeClassIndex];
    const uint16_t Target = std::max<uint16_t>(1, RefillBatch);
    uint16_t Moved        = 0;
    while (Moved < Target && Deferred.Head)
    {
        void *Block = Deferred.Head;
        Deferred.Head = *reinterpret_cast<void **>(Block);
        --Deferred.Count;
        DeferredBytes -= BlockSize;
        List.push(Block);
        CurrentBytes += BlockSize;
        ++Moved;
    }

    if (!Deferred.Head)
    {
        Deferred.SpanHint = nullptr;
    }
}

void ThreadCache::spillToDeferred(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount)
{
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::ThreadCacheSpillDeferred, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0)
    {
        return;
    }

    FreeList &List             = FreeLists[SizeClassIndex];
    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    uint16_t Spilled           = 0;
    while (Spilled < RequestedCount && !List.isEmpty())
    {
        void *Block  = List.pop();
        CurrentBytes -= BlockSize;
        *reinterpret_cast<void **>(Block) = Deferred.Head;
        Deferred.Head                     = Block;
        ++Deferred.Count;
        DeferredBytes += BlockSize;
        ++Spilled;
    }

    if (Deferred.SpanHint == nullptr)
    {
        Deferred.SpanHint = List.getSpanHint();
    }

    if (List.isEmpty())
    {
        List.setSpanHint(nullptr);
    }
}

void ThreadCache::drainDeferredClassToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount)
{
    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0)
    {
        return;
    }

    DeferredFreeList &Deferred = DeferredLists[SizeClassIndex];
    if (!Deferred.Head)
    {
        return;
    }

    void *Chain      = nullptr;
    uint32_t Drained = 0;
    while (Drained < RequestedCount && Deferred.Head)
    {
        void *Block                       = Deferred.Head;
        Deferred.Head                     = *reinterpret_cast<void **>(Block);
        *reinterpret_cast<void **>(Block) = Chain;
        Chain                             = Block;
        --Deferred.Count;
        DeferredBytes -= BlockSize;
        ++Drained;
    }

    if (Chain && Drained > 0)
    {
        CentralPool->returnBatch(SizeClassIndex, Chain, Drained, Deferred.SpanHint);
    }

    if (!Deferred.Head)
    {
        Deferred.SpanHint = nullptr;
    }
}

void ThreadCache::drainDeferredToCentral(bool ForceAll)
{
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::ThreadCacheDrainDeferred);

    if (!ForceAll && DeferredBytes <= DeferredBudgetBytes)
    {
        return;
    }

    if (ForceAll)
    {
        for (size_t I = 0; I < NumSizeClasses; ++I)
        {
            const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));
            drainDeferredClassToCentral(
                static_cast<uint16_t>(I),
                BlockSize,
                DeferredLists[I].Count);
        }
        return;
    }

    const uint16_t DrainBatch = static_cast<uint16_t>(
        std::max<uint32_t>(
            ThreadCacheDeferredDrainMinBatch,
            std::min<uint32_t>(
                ThreadCacheDeferredDrainMaxBatch,
                RefillBatch)));
    // M3: 热路径批量上限(8 批) —— 单次 free 不再允许扫过全部 size class
    // 造成毫秒级尾部延迟; 超额部分由 onIdle/flushAll 全量回收, 预算收敛
    // 只是被分摊到多次释放上.
    const uint32_t MaxBatches = static_cast<uint32_t>(
        ThreadCacheDeferredDrainHotPathMaxBatches);

    for (uint32_t Batch = 0; Batch < MaxBatches && DeferredBytes > DeferredBudgetBytes; ++Batch)
    {
        bool Drained = false;
        for (size_t Offset = 0; Offset < NumSizeClasses; ++Offset)
        {
            const size_t Index = (LastDeferredDrainClass + Offset) % NumSizeClasses;
            if (!DeferredLists[Index].Head)
            {
                continue;
            }

            const size_t BlockSize   = classIndexToSize(static_cast<uint16_t>(Index));
            const uint16_t Requested = std::min<uint16_t>(
                DeferredLists[Index].Count,
                DrainBatch);
            drainDeferredClassToCentral(
                static_cast<uint16_t>(Index),
                BlockSize,
                Requested);
            LastDeferredDrainClass = (Index + 1) % NumSizeClasses;
            Drained                = true;
            break;
        }

        if (!Drained)
        {
            break;
        }
    }
}

void ThreadCache::drainToCentral(uint16_t SizeClassIndex, size_t BlockSize, uint16_t RequestedCount, MemSpan *SpanHint)
{
    if (SizeClassIndex >= NumSizeClasses || RequestedCount == 0)
    {
        return;
    }

    FreeList &List   = FreeLists[SizeClassIndex];
    void *Chain      = nullptr;
    uint32_t Drained = 0;

    while (Drained < RequestedCount && !List.isEmpty())
    {
        void *Block                       = List.pop();
        *reinterpret_cast<void **>(Block) = Chain;
        Chain                             = Block;
        CurrentBytes                      -= BlockSize;
        ++Drained;
    }

    if (Chain && Drained > 0)
    {
        CentralPool->returnBatch(SizeClassIndex, Chain, Drained, SpanHint);
    }

    if (List.isEmpty())
    {
        List.setSpanHint(nullptr);
    }
}

void ThreadCache::trimToBudget(bool ForceAll)
{
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::ThreadCacheTrimToBudget);

    if (!ForceAll && getTotalRetainedBytes() <= MaxBytes)
    {
        return;
    }

    drainDeferredToCentral(ForceAll);

    constexpr uint16_t MinDrainChunk = ThreadCacheTrimMinDrainChunk;
    constexpr uint16_t MaxDrainChunk = ThreadCacheTrimMaxDrainChunk;
    const uint16_t DrainChunk        = static_cast<uint16_t>(
        std::max<uint32_t>(
            1,
            std::min<uint32_t>(
                MaxDrainChunk,
                std::max<uint32_t>(MinDrainChunk, RefillBatch / 2u))));

    if (ForceAll)
    {
        for (size_t I = 0; I < NumSizeClasses; ++I)
        {
            FreeList &List = FreeLists[I];
            if (List.isEmpty() || List.getCount() == 0)
            {
                continue;
            }

            const size_t BlockSize = classIndexToSize(static_cast<uint16_t>(I));
            drainToCentral(
                static_cast<uint16_t>(I),
                BlockSize,
                List.getCount(),
                List.getSpanHint());
        }
        return;
    }

    const size_t TargetBytes =
        (MaxBytes * ThreadCacheTrimTargetNumerator) /
        ThreadCacheTrimTargetDenominator;
    // M3: 热路径批量上限(4 批 × 8~32 块) —— 与 deferred 排水一致, 单次
    // free 的 trim 工作量有界; 超出预算的部分由 onIdle(帧边界)/flushAll
    // (线程退出)完成, 保留内存不超过触发阈值即渐进收敛.
    const uint32_t MaxBatchesPerPass = static_cast<uint32_t>(
        ThreadCacheTrimHotPathMaxBatches);
    for (uint32_t batch = 0; batch < MaxBatchesPerPass && CurrentBytes > TargetBytes; ++batch)
    {
        bool Drained = false;
        for (size_t offset = 0; offset < NumSizeClasses; ++offset)
        {
            const size_t index = (LastDrainClass + offset) % NumSizeClasses;
            FreeList &List     = FreeLists[index];
            if (List.isEmpty() || List.getCount() == 0)
            {
                continue;
            }

            const size_t BlockSize   = classIndexToSize(static_cast<uint16_t>(index));
            const uint16_t Requested = std::min<uint16_t>(List.getCount(), DrainChunk);
            drainToCentral(
                static_cast<uint16_t>(index),
                BlockSize,
                Requested,
                List.getSpanHint());
            LastDrainClass = (index + 1) % NumSizeClasses;
            Drained        = true;
            break;
        }

        if (!Drained)
        {
            break;
        }
    }
}

}
