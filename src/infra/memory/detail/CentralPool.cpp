//
// Created by Lzorn on 2026/9/24.
//

#include <infra/memory/detail/CentralPool.hpp>

#include <algorithm>
#include <limits>

#include <infra/memory/detail/FreeList.hpp>
#include <infra/memory/detail/MemoryBench.hpp>

namespace infra::impl{
CentralPool::CentralPool(infra::impl::PageAllocator &InPageAllocator, const size_t InEmptySpanRetainBytes)
    : PageAllocator(&InPageAllocator),
      PageSize(InPageAllocator.getPageSize()),
      ActiveBucketShardCount(determineBucketShardCount()),
      EmptySpanRetainBytes(std::max<size_t>(CentralPoolMaxRetainedEmptySpansPerClass, InEmptySpanRetainBytes)),
      PageTable(InPageAllocator.getPageSize()) {
    for (size_t i = 0; i < NumSizeClasses; ++i) {
        Classes[i] = buildSizeClass(InPageAllocator.getPageSize(), SizeClasses[i]);
    }
}

uint32_t CentralPool::fetchBatch(uint16_t SizeClassIndex, void** OutBlocks, uint32_t MaxBlocks) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::CentralPoolFetchBatch, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || !OutBlocks || MaxBlocks == 0) [[unlikely]] {
        return 0;
    }

    const size_t shardIndex                                            = getThreadShardIndex();
    auto &       [ShardLock, PartialSpans, EmptySpans, EmptySpanCount, SpanHighWater] = Buckets[SizeClassIndex].Shards[shardIndex];

    // -------- 快路径：本 shard 已有 partial/empty span, 锁内弹块（无 syscall） --------
    uint32_t Allocated = 0;
    {
        MemSpan*        SpanObj   = nullptr;
        std::lock_guard Lock(ShardLock);

        SpanObj = PartialSpans;
        if (!SpanObj) {
            SpanObj = EmptySpans;
        }

        if (SpanObj) {
            if (SpanObj->isInEmptyList()) {
                removeSpan(EmptySpans, SpanObj);
                SpanObj->setEmpty(false);
                if (EmptySpanCount > 0) {
                    --EmptySpanCount;
                }
            }

            if (!SpanObj->isInPartialList()) {
                insertSpan(PartialSpans, SpanObj);
                SpanObj->setPartial(true);
            }

            Allocated = popBlocksFromSpan(*SpanObj, OutBlocks, MaxBlocks);

            if (SpanObj->isFull() && SpanObj->isInPartialList()) {
                removeSpan(PartialSpans, SpanObj);
                SpanObj->setPartial(false);
            }
        }
    }

    if (Allocated > 0) {
        return Allocated;
    }

    // -------- 慢路径 1：从兄弟 shard 偷块, 避免每 (class, shard) 重复开 span --------
    Allocated = stealBlocks(SizeClassIndex, shardIndex, OutBlocks, MaxBlocks);
    if (Allocated > 0) {
        return Allocated;
    }

    // -------- 慢路径 2：锁外创建新 span（页获取/提交/元数据/页映射注册均为慢操作,
    // 不得持有 class shard 自旋锁） --------
    MemSpan* NewSpan = createSpanForClass(SizeClassIndex, static_cast<uint16_t>(shardIndex));
    if (!NewSpan) [[unlikely]] {
        return 0;
    }

    {
        std::lock_guard Lock(ShardLock);
        insertSpan(PartialSpans, NewSpan);
        NewSpan->setPartial(true);

        // B: 更新高水位(partial+empty span 总数), 供 trim 自适应保留.
        size_t Total = EmptySpanCount;
        for (MemSpan* S = PartialSpans; S; S = S->Next) {
            ++Total;
        }
        SpanHighWater = std::max(SpanHighWater, Total);

        Allocated = popBlocksFromSpan(*NewSpan, OutBlocks, MaxBlocks);

        if (NewSpan->isFull() && NewSpan->isInPartialList()) {
            removeSpan(PartialSpans, NewSpan);
            NewSpan->setPartial(false);
        }
    }

    return Allocated;
}

void CentralPool::returnBatch(uint16_t SizeClassIndex, void* Head, uint32_t Count) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::CentralPoolReturnBatch, SizeClassIndex);

    if (SizeClassIndex >= NumSizeClasses || !Head || Count == 0) {
        return;
    }

    SizeClassBucket &Bucket = Buckets[SizeClassIndex];

    struct SpanBatch {
        MemSpan* SpanObj    = nullptr;
        void*    Head       = nullptr;
        void*    Tail       = nullptr;
        uint32_t Count      = 0;
        uint16_t ShardIndex = 0;
    };

    std::array<SpanBatch, MaxReturnBatchGroups> Batches    = {};
    size_t                                      BatchCount = 0;

    auto FindBatch = [&](MemSpan const* SpanObj) -> SpanBatch * {
        for (size_t i = 0; i < BatchCount; ++i) {
            if (Batches[i].SpanObj == SpanObj) {
                return &Batches[i];
            }
        }

        return nullptr;
    };

    MemSpan* DeferredReleased = nullptr;

    auto FlushSingleBlock = [&](MemSpan* SpanObj, void* Block) {
        if (!SpanObj || !Block) {
            return;
        }

        SizeClassBucketShard &Shard = Bucket.Shards[normalizeShardIndex(SpanObj->getBucketShardIndex())];
        std::lock_guard       Lock(Shard.Lock);
        applyReturnedBatchLocked(Shard, *SpanObj, Block, Block, 1);
        DeferredReleased = trimEmptySpansLocked(Shard, SpanObj->getBytes(), DeferredReleased);
    };

    std::shared_lock IndexLock(SpanIndexMutex);
    void* Current = Head;
    for (uint32_t i = 0; i < Count && Current; ++i) {
        const auto Address = reinterpret_cast<uintptr_t>(Current);
        MemSpan* SpanObj = PageTable.lookup(Address);
        if (!SpanObj || SpanObj->isReleased() || SpanObj->getSizeClassIndex() != SizeClassIndex ||
            !isBlockInSpan(*SpanObj, Current) ||
            (Address - reinterpret_cast<uintptr_t>(SpanObj->getSpanBase())) % SpanObj->getBlockSize() != 0) {
            // C2: 校验失败说明 freelist 已被写坏(跨类/已释放/越界块), 此时无法
            // 信任链上后续节点的 next 指针, 安全选择是丢弃剩余块(泄漏而非堆破坏);
            // 已分组的合法块仍在下方 flush 归还. 正常路径下不会到达此处.
            break;
        }
        void* Next = obfuscateBlockLink(Current, *reinterpret_cast<void **>(Current));

        SpanBatch* Batch = FindBatch(SpanObj);
        if (!Batch) {
            if (BatchCount < Batches.size()) {
                Batch             = &Batches[BatchCount++];
                Batch->SpanObj    = SpanObj;
                Batch->ShardIndex = SpanObj->getBucketShardIndex();
            }
            else {
                FlushSingleBlock(SpanObj, Current);
                Current  = Next;
                continue;
            }
        }

        *reinterpret_cast<void **>(Current) = obfuscateBlockLink(Current, Batch->Head);
        Batch->Head                         = Current;
        if (!Batch->Tail) {
            Batch->Tail = Current;
        }
        ++Batch->Count;
        Current = Next;
    }

    for (size_t i = 0; i < BatchCount; ++i) {
        auto const&[SpanObj, BatchHead, Tail, BatchBlocks, ShardIndex] = Batches[i];
        if (!SpanObj || BatchBlocks == 0) {
            continue;
        }

        SizeClassBucketShard &    Shard = Bucket.Shards[normalizeShardIndex(ShardIndex)];
        std::lock_guard Lock(Shard.Lock);
        applyReturnedBatchLocked(Shard, *SpanObj, BatchHead, Tail, BatchBlocks);
        DeferredReleased = trimEmptySpansLocked(Shard, SpanObj->getBytes(), DeferredReleased);
    }

    // 锁外完成空 span 的页映射反注册与页归还（syscall 不进自旋锁）
    IndexLock.unlock();
    releaseDeferredSpans(DeferredReleased);
}

size_t CentralPool::determineBucketShardCount() noexcept {
    const size_t Hardware = std::thread::hardware_concurrency();
    const size_t Desired  = Hardware == 0
                                ? CentralPoolMinShardCount
                                : Hardware * CentralPoolShardScale;
    return std::max<size_t>(
                            CentralPoolMinShardCount,
                            std::min<size_t>(Desired, CentralPoolBucketMaxShardCount));
}


CentralPool::PageToSpanPoolStats CentralPool::getPageToSpanPoolStats() {
    PageToSpanPoolStats stats;

    // 两级页表: 注册页数由原子计数维护, 统计无需遍历/加锁.
    stats.EntryCount = PageTable.registeredCount();

    {
        std::lock_guard storageLock(SpanStorageMutex);
        const size_t    Allocated  = SpanPoolAllocatedCount.load(std::memory_order_relaxed);
        const size_t    Free       = SpanPoolFreeCount.load(std::memory_order_relaxed);
        stats.SpanObjectsAllocated = Allocated;
        stats.SpanObjectsInUse     = Allocated >= Free ? Allocated - Free : 0;
    }

    stats.SpanObjectPoolUsageRatio = toUsageRatio(stats.SpanObjectsInUse, stats.SpanObjectsAllocated);
    return stats;
}

SizeClass CentralPool::buildSizeClass(size_t PageSize, uint32_t BlockSize) noexcept {
    const auto AlignedBlockSize = static_cast<uint32_t>(alignup(static_cast<size_t>(BlockSize), SmallBlockAlignment));

    // @note: 每个 span 的目标块数 ≈ 128, 把 span 创建(页获取/commit/页映射注册)
    //        的固定开销摊薄到足够多的块上; span 字节【严格】限制在 [128KB, 2MB].
    //        旧策略以 max(32, ...) 为块数下限, 压过 2MB 上限, 使 128KB/256KB 类
    //        span 膨胀到 4MB/8MB(单 span 页表注册 1024~2048 页, 空 span 保留
    //        8~16MB/分片). 现在先钳制字节再反推块数: 256KB 类 → 8 块/2MB span.
    const size_t TargetSpanBytes = std::clamp<size_t>(
        static_cast<size_t>(AlignedBlockSize) * 128,
        128u * 1024u,
        2u * 1024u * 1024u);

    size_t SpanBytes = std::min<size_t>(alignup(TargetSpanBytes, PageSize), 2u * 1024u * 1024u);
    size_t Blocks    = std::max<size_t>(4, SpanBytes / AlignedBlockSize);

    SpanBytes = alignup(Blocks * static_cast<size_t>(AlignedBlockSize), PageSize);
    size_t Pages = std::max<size_t>(1, SpanBytes / PageSize);
    SpanBytes    = Pages * PageSize;
    Blocks       = SpanBytes / AlignedBlockSize;

    if (Blocks > static_cast<size_t>(std::numeric_limits<uint16_t>::max())) {
        Blocks = std::numeric_limits<uint16_t>::max();
    }
    if (Pages > static_cast<size_t>(std::numeric_limits<uint16_t>::max())) {
        Pages = std::numeric_limits<uint16_t>::max();
    }

    SizeClass Info;
    Info.BlockSize     = AlignedBlockSize;
    Info.BlocksPerSpan = static_cast<uint16_t>(Blocks);
    Info.PagesPerSpan  = static_cast<uint16_t>(Pages);
    return Info;
}

size_t CentralPool::warmupClass(uint16_t ClassIndex, uint32_t SpansPerShard, size_t &RemainingBudget) {
    if (ClassIndex >= NumSizeClasses || SpansPerShard == 0) {
        return 0;
    }

    // 预算哨兵约定(消除 0 的双重含义): SIZE_MAX = 不限制; 其余值 = 剩余预算,
    // 扣减至 0 即耗尽. 旧实现用 0 同时表达"无上限"与"恰好耗尽", 预算恰等于
    // 一个 span 时后续 shard 会继续无限制预热.
    constexpr size_t UnlimitedBudget = std::numeric_limits<size_t>::max();

    const SizeClass &Info      = Classes[ClassIndex];
    const size_t     SpanBytes = static_cast<size_t>(Info.BlocksPerSpan) * Info.BlockSize;
    size_t           Created   = 0;

    // 语义: 每个 shard 至少拥有 SpansPerShard 个可分配 span(幂等).
    // 已覆盖的 shard 全部跳过, 因此重复调用不会继续在别的 shard 上新建.
    for (size_t ShardIndex = 0; ShardIndex < ActiveBucketShardCount; ++ShardIndex) {
        SizeClassBucketShard &Shard = Buckets[ClassIndex].Shards[ShardIndex];

        size_t Existing = 0;
        {
            std::lock_guard Lock(Shard.Lock);
            for (MemSpan *It = Shard.PartialSpans; It; It = It->Next) {
                ++Existing;
            }
            Existing += Shard.EmptySpanCount;
        }
        if (Existing >= SpansPerShard) {
            continue;
        }

        for (size_t Need = Existing; Need < SpansPerShard; ++Need) {
            if (RemainingBudget != UnlimitedBudget && SpanBytes > RemainingBudget) {
                return Created;
            }

            // 锁外创建(页获取/commit/页表注册均为慢操作).
            MemSpan *SpanObj = createSpanForClass(ClassIndex, static_cast<uint16_t>(ShardIndex));
            if (!SpanObj) {
                return Created;
            }

            {
                std::lock_guard Lock(Shard.Lock);
                // C3 修复: 预热的全空闲 span 挂 EmptySpans(而非 PartialSpans),
                // 使 EmptySpanCount/trimEmptySpansLocked 口径正确, 之后可被
                // 正常 trim 回收; fetchBatch 同样能从 EmptySpans 供块.
                if (!SpanObj->isInEmptyList()) {
                    insertSpan(Shard.EmptySpans, SpanObj);
                    SpanObj->setEmpty(true);
                    ++Shard.EmptySpanCount;
                }
                // B: 更新高水位(预热期间的空 span 数).
                size_t Total = Shard.EmptySpanCount;
                for (MemSpan* S = Shard.PartialSpans; S; S = S->Next) {
                    ++Total;
                }
                Shard.SpanHighWater = std::max(Shard.SpanHighWater, Total);
            }

            if (RemainingBudget != UnlimitedBudget) {
                RemainingBudget -= SpanBytes;
            }
            ++Created;
        }
    }

    return Created;
}

MemSpan *CentralPool::createSpanForClass(uint16_t ClassIndex, uint16_t ShardIndex) {
    const SizeClass Info     = Classes[ClassIndex];
    PageSpan        PageSpan = PageAllocator->acquireSpan(Info.PagesPerSpan);
    if (!PageSpan.isValid()) [[unlikely]] {
        return nullptr;
    }

    MemSpan* SpanRawPtr = acquireSpanObject(ClassIndex);
    if (!SpanRawPtr) [[unlikely]] {
        PageAllocator->releaseSpan(PageSpan);
        return nullptr;
    }

    SpanRawPtr->setup(
                      Info.BlockSize,
                      Info.BlocksPerSpan,
                      ClassIndex,
                      ShardIndex,
                      PageSpan.Base,
                      PageSpan);

    if (!registerSpanPages(*SpanRawPtr)) {
        PageAllocator->releaseSpan(SpanRawPtr->getBackingSpan());
        releaseSpanObject(SpanRawPtr);
        return nullptr;
    }

    // 不挂任何列表：由调用方（fetchBatch）在持有 shard 锁后插入
    return SpanRawPtr;
}

MemSpan *CentralPool::trimEmptySpansLocked(SizeClassBucketShard &Shard, const size_t SpanBytes, MemSpan* DeferredHead) {
    // A: 按可配置字节预算折算保留上限(下限 2, 上限 8).
    const size_t ByteLimit = std::clamp<size_t>(
        EmptySpanRetainBytes / std::max<size_t>(1, SpanBytes),
        CentralPoolMaxRetainedEmptySpansPerClass,
        8);
    // B: 自适应 —— 保留数不低于本分片该类最近需求高水位, 使帧式突发工作集
    //    能跨帧复用空 span, 不再每帧"释放→重建"大 span(8KB/16KB 类尤其明显).
    const size_t RetainLimit = std::max(ByteLimit, std::min<size_t>(Shard.SpanHighWater, 8));

    while (Shard.EmptySpanCount > RetainLimit) {
        MemSpan* SpanObj = Shard.EmptySpans;
        if (!SpanObj) {
            break;
        }

        removeSpan(Shard.EmptySpans, SpanObj);
        SpanObj->setEmpty(false);
        if (Shard.EmptySpanCount > 0) {
            --Shard.EmptySpanCount;
        }

        // 立即发布退休状态，页表注销前的读者也可拒绝此 span。
        SpanObj->setReleased(true);
        SpanObj->Next = DeferredHead;
        DeferredHead  = SpanObj;
    }

    return DeferredHead;
}

void CentralPool::releaseDeferredSpans(MemSpan* Head) {
    while (Head) {
        MemSpan* SpanObj = Head;
        Head             = SpanObj->Next;
        SpanObj->Next    = nullptr;

        unregisterSpanPages(*SpanObj);
        PageAllocator->releaseSpan(SpanObj->getBackingSpan());
        releaseSpanObject(SpanObj);
    }
}

MemSpan *CentralPool::acquireSpanObject(uint16_t ClassIndex) {
    // span 对象池的分配/回收频率较低，用 SpanStorageMutex 串行化，
    // 避免无锁栈的 ABA 问题（同一 MemSpan 指针被并发 pop 后重新 push）。
    std::lock_guard storageLock(SpanStorageMutex);

    auto popHeadLocked = [](std::atomic<MemSpan *> &Head) -> MemSpan * {
        MemSpan* Node = Head.load(std::memory_order_relaxed);
        if (Node) {
            Head.store(Node->PoolNext, std::memory_order_relaxed);
            Node->PoolNext = nullptr;
        }
        return Node;
    };

    auto acquireLocked = [&](std::atomic<MemSpan *> &Head) -> MemSpan * {
        MemSpan* Node = popHeadLocked(Head);
        if (Node) {
            SpanPoolFreeCount.fetch_sub(1, std::memory_order_relaxed);
            Node->reset();
            noteSpanAcquiredLocked(Node);
        }
        return Node;
    };

    if (ClassIndex < NumSizeClasses) {
        if (MemSpan* ClassSpan = acquireLocked(SpanClassFreeLists[ClassIndex])) {
            return ClassSpan;
        }
    }

    if (MemSpan* GenericSpan = acquireLocked(SpanFreeList)) {
        return GenericSpan;
    }

    if (!growSpanPoolLocked()) {
        return nullptr;
    }

    if (ClassIndex < NumSizeClasses) {
        if (MemSpan* ClassSpan = acquireLocked(SpanClassFreeLists[ClassIndex])) {
            return ClassSpan;
        }
    }

    if (MemSpan* GenericSpan = acquireLocked(SpanFreeList)) {
        return GenericSpan;
    }

    return nullptr;
}

void CentralPool::releaseSpanObject(MemSpan* InSpan) {
    if (!InSpan) {
        return;
    }

    std::lock_guard storageLock(SpanStorageMutex);

    const uint16_t ClassIndex = InSpan->getSizeClassIndex();
    std::atomic<MemSpan *> &Head =
        ClassIndex < NumSizeClasses ? SpanClassFreeLists[ClassIndex] : SpanFreeList;
    InSpan->PoolNext = Head.load(std::memory_order_relaxed);
    Head.store(InSpan, std::memory_order_relaxed);

    SpanPoolFreeCount.fetch_add(1, std::memory_order_relaxed);
    noteSpanReleasedLocked(InSpan);
}

bool CentralPool::growSpanPoolLocked() {
    // 调用方必须已持有 SpanStorageMutex。
    // @note P1/P4: chunk 改从元数据预算切出(独占 region, 不再用系统 new 或
    //         单调 BootstrapArena): 全局 new/delete 被替换后不发生自递归/
    //         自锁, 且整块空闲时可归还系统(见 shrinkSpanPool).
    const MetadataChunk ChunkMemory = MetadataBudget::self().acquireChunk(
        EMetadataCategory::SpanPool,
        sizeof(MemSpan) * SpanPoolChunkSize,
        alignof(MemSpan));
    if (!ChunkMemory.isValid()) {
        return false;
    }

    auto*    ChunkBase = static_cast<MemSpan *>(ChunkMemory.Base);
    MemSpan* LocalHead = nullptr;
    MemSpan* LocalTail = nullptr;
    for (size_t i = 0; i < SpanPoolChunkSize; ++i) {
        std::construct_at(&ChunkBase[i]);
        ChunkBase[i].PoolNext = LocalHead;
        LocalHead             = &ChunkBase[i];
        if (!LocalTail) {
            LocalTail = &ChunkBase[i];
        }
    }

    // 持有锁，直接串接新旧链表（无需 CAS）。
    if (LocalTail) {
        LocalTail->PoolNext = SpanFreeList.load(std::memory_order_relaxed);
    }
    SpanFreeList.store(LocalHead, std::memory_order_relaxed);

    SpanPoolChunks.push_back(SpanPoolChunkRecord{ChunkBase, SpanPoolChunkSize, ChunkMemory, SpanPoolChunkSize});
    SpanPoolAllocatedCount.fetch_add(SpanPoolChunkSize, std::memory_order_relaxed);
    SpanPoolFreeCount.fetch_add(SpanPoolChunkSize, std::memory_order_relaxed);
    return true;
}

void CentralPool::noteSpanAcquiredLocked(MemSpan* InSpan) noexcept {
    const uintptr_t Address = reinterpret_cast<uintptr_t>(InSpan);
    for (SpanPoolChunkRecord &Chunk : SpanPoolChunks) {
        const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk.Base);
        const uintptr_t End   = Begin + Chunk.SpanCount * sizeof(MemSpan);
        if (Address >= Begin && Address < End) {
            if (Chunk.FreeCount > 0) {
                --Chunk.FreeCount;
            }
            return;
        }
    }
}

void CentralPool::noteSpanReleasedLocked(MemSpan* InSpan) noexcept {
    const uintptr_t Address = reinterpret_cast<uintptr_t>(InSpan);
    for (SpanPoolChunkRecord &Chunk : SpanPoolChunks) {
        const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk.Base);
        const uintptr_t End   = Begin + Chunk.SpanCount * sizeof(MemSpan);
        if (Address >= Begin && Address < End) {
            if (Chunk.FreeCount < Chunk.SpanCount) {
                ++Chunk.FreeCount;
            }
            return;
        }
    }
}

bool CentralPool::shrinkSpanPool() {
    std::lock_guard storageLock(SpanStorageMutex);
    return shrinkSpanPoolLocked();
}

bool CentralPool::shrinkSpanPoolLocked() {
    // P4: 找一个空闲率 100% 的 chunk, 从全部自由链摘除其 span 后整块归还.
    for (size_t Index = 0; Index < SpanPoolChunks.size(); ++Index) {
        SpanPoolChunkRecord &Chunk = SpanPoolChunks[Index];
        if (!Chunk.Base || Chunk.FreeCount != Chunk.SpanCount) {
            continue;
        }

        const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk.Base);
        const uintptr_t End   = Begin + Chunk.SpanCount * sizeof(MemSpan);

        struct RemovedBatch {
            MemSpan* Head  = nullptr;
            size_t   Count = 0;
        };
        auto RemoveFrom = [Begin, End](std::atomic<MemSpan *> &Head) -> RemovedBatch {
            RemovedBatch Batch;
            MemSpan*     Kept = nullptr;
            MemSpan*     Node = Head.load(std::memory_order_relaxed);
            while (Node) {
                MemSpan* Next = Node->PoolNext;
                const uintptr_t Address = reinterpret_cast<uintptr_t>(Node);
                if (Address >= Begin && Address < End) {
                    Node->PoolNext = Batch.Head;
                    Batch.Head     = Node;
                    ++Batch.Count;
                }
                else {
                    Node->PoolNext = Kept;
                    Kept           = Node;
                }
                Node = Next;
            }
            Head.store(Kept, std::memory_order_relaxed);
            return Batch;
        };

        RemovedBatch Removed = RemoveFrom(SpanFreeList);
        for (std::atomic<MemSpan *> &ClassHead : SpanClassFreeLists) {
            RemovedBatch Batch = RemoveFrom(ClassHead);
            if (!Batch.Head) {
                continue;
            }
            MemSpan* Tail = Batch.Head;
            while (Tail->PoolNext) {
                Tail = Tail->PoolNext;
            }
            Tail->PoolNext = Removed.Head;
            Removed.Head   = Batch.Head;
            Removed.Count += Batch.Count;
        }

        if (Removed.Count != Chunk.SpanCount) {
            // 防御: 记账不一致(不应发生)——摘除的 span 放回通用链, 放弃回缩.
            if (Removed.Head) {
                MemSpan* Tail = Removed.Head;
                while (Tail->PoolNext) {
                    Tail = Tail->PoolNext;
                }
                Tail->PoolNext = SpanFreeList.load(std::memory_order_relaxed);
                SpanFreeList.store(Removed.Head, std::memory_order_relaxed);
            }
            return false;
        }

        MetadataBudget::self().releaseChunk(EMetadataCategory::SpanPool, Chunk.Memory);
        if (SpanPoolAllocatedCount.load(std::memory_order_relaxed) >= Chunk.SpanCount) {
            SpanPoolAllocatedCount.fetch_sub(Chunk.SpanCount, std::memory_order_relaxed);
        }
        if (SpanPoolFreeCount.load(std::memory_order_relaxed) >= Chunk.SpanCount) {
            SpanPoolFreeCount.fetch_sub(Chunk.SpanCount, std::memory_order_relaxed);
        }
        SpanPoolChunks.erase(SpanPoolChunks.begin() + static_cast<std::ptrdiff_t>(Index));
        return true;
    }

    return false;
}

bool CentralPool::registerSpanPages(MemSpan &InSpan) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::CentralSpanRegisterPages, InSpan.getSizeClassIndex());

    if (!InSpan.getBackingSpan().isValid()) {
        return false;
    }

    const auto   Base      = reinterpret_cast<uintptr_t>(InSpan.getSpanBase());
    const size_t PageCount = InSpan.getBackingSpan().PageCount;

    std::unique_lock IndexLock(SpanIndexMutex);
    for (size_t I = 0; I < PageCount; ++I) {
        if (!PageTable.registerPage(Base + I * PageSize, &InSpan)) {
            while (I != 0) {
                PageTable.unregisterPage(Base + --I * PageSize);
            }
            return false;
        }
    }

    return true;
}


void CentralPool::unregisterSpanPages(const MemSpan &InSpan) {
    INFRA_MEM_BENCH_SCOPE_SC(EMemoryBenchPoint::CentralSpanUnregisterPages, InSpan.getSizeClassIndex());

    if (!InSpan.getBackingSpan().isValid()) {
        return;
    }

    const uintptr_t Base      = reinterpret_cast<uintptr_t>(InSpan.getSpanBase());
    const size_t    PageCount = InSpan.getBackingSpan().PageCount;

    std::unique_lock IndexLock(SpanIndexMutex);
    for (size_t I = 0; I < PageCount; ++I) {
        PageTable.unregisterPage(Base + I * PageSize);
    }
}

bool CentralPool::isBlockInSpan(const MemSpan &InSpan, const void* Ptr) noexcept {
    if (!InSpan.getSpanBase() || InSpan.getBlockSize() == 0 || InSpan.getTotalBlocks() == 0) {
        return false;
    }

    const uintptr_t Address = reinterpret_cast<uintptr_t>(Ptr);
    const uintptr_t Begin   = reinterpret_cast<uintptr_t>(InSpan.getSpanBase());
    const uintptr_t End     = Begin + static_cast<uintptr_t>(InSpan.getBlockSize()) * static_cast<uintptr_t>(InSpan.
                                  getTotalBlocks());
    return Address >= Begin && Address < End;
}

void CentralPool::applyReturnedBatchLocked(SizeClassBucketShard &Shard,
                                           MemSpan &             InSpan,
                                           void*                 BatchHead,
                                           void*                 BatchTail,
                                           uint32_t              BatchCount) {
    if (BatchCount == 0 || !BatchHead || !BatchTail || InSpan.isReleased()) {
        return;
    }

    const bool WasFull = InSpan.isFull();
    InSpan.pushBatch(BatchHead, BatchTail, BatchCount);

    if (WasFull) {
        insertSpan(Shard.PartialSpans, &InSpan);
        InSpan.setPartial(true);
    }

    if (InSpan.isEmpty()) {
        if (InSpan.isInPartialList()) {
            removeSpan(Shard.PartialSpans, &InSpan);
            InSpan.setPartial(false);
        }

        if (!InSpan.isInEmptyList()) {
            insertSpan(Shard.EmptySpans, &InSpan);
            InSpan.setEmpty(true);
            ++Shard.EmptySpanCount;
        }
    }
}

void CentralPool::insertSpan(MemSpan*&Head, MemSpan* InSpan) {
    InSpan->Prev = nullptr;
    InSpan->Next = Head;
    if (Head) {
        Head->Prev = InSpan;
    }
    Head = InSpan;
}

void CentralPool::removeSpan(MemSpan*&Head, MemSpan* InSpan) {
    if (InSpan->Prev) {
        InSpan->Prev->Next = InSpan->Next;
    }
    else {
        Head = InSpan->Next;
    }

    if (InSpan->Next) {
        InSpan->Next->Prev = InSpan->Prev;
    }

    InSpan->Next = nullptr;
    InSpan->Prev = nullptr;
}

uint32_t CentralPool::stealBlocks(
    uint16_t SizeClassIndex,
    size_t   OwnShardIndex,
    void**   OutBlocks,
    uint32_t MaxBlocks) {
    SizeClassBucket &Bucket = Buckets[SizeClassIndex];

    // 只探测相邻的少数 shard, 且用 tryLock 避免阻塞在他人锁上。
    constexpr size_t MaxProbe = 4;
    for (size_t Probe = 1; Probe <= MaxProbe; ++Probe) {
        const size_t Index = (OwnShardIndex + Probe) % ActiveBucketShardCount;
        if (Index == OwnShardIndex) {
            continue;
        }

        SizeClassBucketShard &Other = Bucket.Shards[Index];
        if (!Other.Lock.tryLock()) {
            continue;
        }

        MemSpan* SpanObj = Other.PartialSpans;
        if (!SpanObj || SpanObj->isFull()) {
            Other.Lock.unlock();
            continue;
        }

        // 只偷块, 不迁移 span 所有权: BucketShardIndex 不变,
        // 归还时仍会路由回属主 shard, 避免与 returnBatch 的无锁索引读竞争。
        const uint32_t Got = popBlocksFromSpan(*SpanObj, OutBlocks, MaxBlocks);

        if (SpanObj->isFull() && SpanObj->isInPartialList()) {
            removeSpan(Other.PartialSpans, SpanObj);
            SpanObj->setPartial(false);
        }

        Other.Lock.unlock();

        if (Got > 0) {
            return Got;
        }
    }

    return 0;
}

CentralPool::BlockProbe CentralPool::probeBlock(const void* Ptr) const noexcept {
    BlockProbe Probe;
    if (!Ptr) {
        return Probe;
    }

    // 无锁反查(不取 SpanIndexMutex 读锁): 页表原子条目 + 注册/反注册顺序
    // 已保证 lookup 要么返回"setup 已完成的活 span"(字段在存活期内只读),
    // 要么返回 nullptr(反注册后)。span 的 reset() 只发生在 acquire 时
    // (unregister 之后), setup() 在 register 之前完成, 因此任何 lookup 命中
    // 的描述符都处于一致状态, 不存在"半初始化/半复用"的撕裂读。
    // 释放热路径(每块一次反查)因此保持零锁, 多线程释放不再共享同一把
    // shared_mutex(此前 8 线程 reuse 反查吞吐劣化 ~4 倍)。
    const MemSpan* SpanObj = PageTable.lookup(reinterpret_cast<uintptr_t>(Ptr));
    if (!SpanObj || SpanObj->isReleased()) {
        return Probe;
    }

    // C1 修复: 热字段一次性读入局部(各自对齐读, 无撕裂), 并二次查页表以
    // 检测 teardown 竞争 —— span 在两次 lookup 间被反注册/复用则返回无效,
    // 避免对已 reset 的 span(BlockSize==0)做除零或野指针运算.
    const uintptr_t SpanBase    = reinterpret_cast<uintptr_t>(SpanObj->getSpanBase());
    const uint32_t  BlockSize   = SpanObj->getBlockSize();
    const uint16_t  TotalBlocks = SpanObj->getTotalBlocks();
    const uint16_t  ClassIndex  = SpanObj->getSizeClassIndex();

    if (PageTable.lookup(reinterpret_cast<uintptr_t>(Ptr)) != SpanObj) {
        return Probe;
    }
    if (SpanBase == 0 || BlockSize == 0 || TotalBlocks == 0) {
        return Probe;
    }

    const size_t BlockRange = static_cast<size_t>(BlockSize) * TotalBlocks;
    if (reinterpret_cast<uintptr_t>(Ptr) < SpanBase ||
        reinterpret_cast<uintptr_t>(Ptr) - SpanBase >= BlockRange) {
        return Probe;
    }

    const size_t     BlockIndex = (reinterpret_cast<uintptr_t>(Ptr) - SpanBase) / BlockSize;
    std::byte* const RawPtr     = reinterpret_cast<std::byte *>(SpanBase) + BlockIndex * BlockSize;

    Probe.Valid          = true;
    Probe.SizeClassIndex = ClassIndex;
    Probe.BlockSize      = BlockSize;
    Probe.RawPtr         = RawPtr;
    Probe.UserOffset     = reinterpret_cast<uintptr_t>(Ptr) - reinterpret_cast<uintptr_t>(RawPtr);
    return Probe;
}

uint32_t CentralPool::popBlocksFromSpan(MemSpan &SpanObj, void** OutBlocks, uint32_t MaxBlocks) noexcept {
    uint32_t Allocated = 0;
    while (Allocated < MaxBlocks) {
        void* Block = SpanObj.popBlock();
        if (!Block) {
            break;
        }

        OutBlocks[Allocated] = Block;
        ++Allocated;
    }
    return Allocated;
}

double CentralPool::toUsageRatio(size_t Used, size_t Capacity) noexcept {
    if (Capacity == 0) {
        return 0.0;
    }

    return static_cast<double>(Used) / static_cast<double>(Capacity);
}

bool CentralPool::isPoolSpanObject(const MemSpan* Ptr) const {
    if (!Ptr) {
        return true; // 链尾视为合法
    }

    const uintptr_t Address = reinterpret_cast<uintptr_t>(Ptr);
    for (const SpanPoolChunkRecord &Chunk : SpanPoolChunks) {
        const uintptr_t Begin = reinterpret_cast<uintptr_t>(Chunk.Base);
        const uintptr_t End   = Begin + Chunk.SpanCount * sizeof(MemSpan);
        if (Address >= Begin && Address < End) {
            return true;
        }
    }
    return false;
}

void CentralPool::checkSpanList(
    HeapIntegrityReport &Report,
    const MemSpan*       Head,
    const uint16_t       ExpectedClass,
    const bool           ExpectEmpty,
    const size_t         ExpectedEmptyCount) const {
    if (!Head) {
        return;
    }

    const MemSpan* Node  = Head;
    const MemSpan* Prev  = nullptr;
    size_t         Steps = 0;
    size_t         Empty = 0;
    constexpr size_t MaxSteps = 1u << 20;

    while (Node) {
        // 先做对象池范围校验, 再解引用任何字段(损坏的 Next 不会引发野指针读).
        if (!isPoolSpanObject(Node)) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "span list link escapes span pool");
            return;
        }
        if (++Steps > MaxSteps) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "span list exceeds bound (cycle suspected)");
            return;
        }
        if (Node->Prev != Prev) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "span list back-link mismatch");
            return;
        }
        if (Node->getSizeClassIndex() != ExpectedClass) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "span class mismatch in bucket list");
            return;
        }
        // 状态约束: empty 列表只装空 span; partial 列表允许 empty(stealBlocks
        // 把兄弟分片 span 偷空后其仍在 partial 列表, 属合法瞬时态)但不得是 full.
        if (ExpectEmpty ? !Node->isEmpty() : Node->isFull()) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "span state mismatch in bucket list");
            return;
        }
        if (Node->isReleased()) {
            Report.addIssue(EHeapIssueKind::Structure,
                            reinterpret_cast<uintptr_t>(Node), 0,
                            "released span still linked in bucket list");
            return;
        }
        if (ExpectEmpty) {
            ++Empty;
        }
        Prev = Node;
        Node = Node->Next;
    }

    if (ExpectEmpty && Empty != ExpectedEmptyCount) {
        Report.addIssue(EHeapIssueKind::Structure,
                        reinterpret_cast<uintptr_t>(Head), 0,
                        "empty span list count mismatch");
    }
}
}
