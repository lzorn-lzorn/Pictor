//
// Created by Lzorn on 2026/9/23.
//
#include <infra/memory/detail/PageAllocator.hpp>

#include <infra/memory/detail/MemoryBench.hpp>

namespace pictor::infra::impl{
PageAllocator::PageAllocator(const AllocatorConfig &InConfig)
    : Config(InConfig)
  , PageSize(VirtualMemory::getSystemPageSize())
  , ActiveShardCount(determineShardCount()) {
    if (ActiveShardCount == 0) [[unlikely]] {
        return;
    }

    ShardsMemory = MetadataBudget::self().acquireChunk(
                                                       EMetadataCategory::RegionCursor,
                                                       sizeof(Shard) * ActiveShardCount,
                                                       alignof(Shard));
    if (!ShardsMemory.isValid()) [[unlikely]] {
        ActiveShardCount = 0;
        return;
    }

    Shards = static_cast<Shard *>(ShardsMemory.Base);
    for (size_t I = 0; I < ActiveShardCount; ++I) {
        new(Shards + I) Shard{};
        // 交错分配 RegionId，使不同 shard 的 ID 分布均匀
        Shards[I].NextRegionId = (I == 0) ? ActiveShardCount : I;
    }
}

PageAllocator::~PageAllocator() {
    if (!Shards) [[unlikely]] {
        return;
    }

    for (size_t I = 0; I < ActiveShardCount; ++I) {
        Shard &ShardState = Shards[I];
        {
            std::lock_guard Lock(ShardState.Mutex);
            RegionCursor*   Cursor = ShardState.RegionsHead;
            ShardState.RegionsHead = nullptr;
            while (Cursor) {
                RegionCursor* Next = Cursor->Next;
                VirtualMemory::release(Cursor->Region);
                const MetadataChunk CursorMemory = Cursor->CursorMemory;
                Cursor->~RegionCursor();
                MetadataBudget::self().releaseChunk(EMetadataCategory::RegionCursor, CursorMemory);
                Cursor = Next;
            }
        }

        // 手动调用析构（bootstrap 内存不会自动析构）
        ShardState.~Shard();
    }

    // Shards 数组来自元数据预算的独占 region, 整块归还.
    MetadataBudget::self().releaseChunk(EMetadataCategory::RegionCursor, ShardsMemory);
    Shards           = nullptr;
    ActiveShardCount = 0;
}

PageAllocator::RegionIndexPoolStats PageAllocator::getRegionIndexPoolStats() {
    RegionIndexPoolStats Stats;

    for (size_t I = 0; I < ActiveShardCount; ++I) {
        Shard &ShardState = Shards[I];
        // 统计为近似值: 忙碌分片跳过, 避免 HUD/遥测轮询与分配路径互卡.
        if (!ShardState.Mutex.tryLock()) {
            ++Stats.SkippedShards;
            continue;
        }

        // Region 数量: 遍历 intrusive 链表（比 deque 遍历更缓存友好）
        for (RegionCursor* Cursor = ShardState.RegionsHead;
             Cursor != nullptr;
             Cursor = Cursor->Next) {
            ++Stats.RegionCount;
        }

        Stats.EntryCount                 += ShardState.RegionIndex.size();
        Stats.Level1NodesUsed            += ShardState.RegionIndex.getLevel1NodesUsed();
        Stats.Level1NodesCapacity        += ShardState.RegionIndex.getLevel1NodesCapacity();
        Stats.Level2NodesUsed            += ShardState.RegionIndex.getLevel2NodesUsed();
        Stats.Level2NodesCapacity        += ShardState.RegionIndex.getLevel2NodesCapacity();
        Stats.PoolExhaustionWarningCount += ShardState.RegionIndex.getPoolExhaustionFailureCount();

        ShardState.Mutex.unlock();
    }

    Stats.Level1UsageRatio = toUsageRatio(Stats.Level1NodesUsed, Stats.Level1NodesCapacity);
    Stats.Level2UsageRatio = toUsageRatio(Stats.Level2NodesUsed, Stats.Level2NodesCapacity);
    return Stats;
}

PageSpan PageAllocator::acquireSpan(size_t PageCount) {
    INFRA_MEM_BENCH_SCOPE(EMemoryBenchPoint::PageAllocatorAcquireSpan);

    if (PageCount == 0 || PageSize == 0 || ActiveShardCount == 0) [[unlikely]] {
        return {};
    }

    /**
     * @notice: 页数 × 页大小乘法回绕防护 —— 调用方传入超大 PageCount 时乘积回绕成小值,
     *      会 reserve 偏小的 region 却记录超大的 PageCount, 导致后续 commit/触页越界.
     * @TODO: 先拒绝再进入分配.
     */
    if (PageCount > std::numeric_limits<size_t>::max() / PageSize) [[unlikely]] {
        return {};
    }

    Shard &ShardState = getShardForCurrentThread();

    enum class PendingKind : uint8_t {
        None,
        FreeSpan,     // 空闲 span 命中（可能发生拆分）
        BumpExisting, // 既有 region bump
        BumpNew,      // 新建 region bump
    };

    PendingKind   Kind          = PendingKind::None;
    RegionCursor* CommitCursor  = nullptr;
    bool          IndexInserted = false;
    PageSpan      PendingSpan;
    
    {
        std::lock_guard Lock(ShardState.Mutex);

        // 路径 1: 空闲 span 命中（支持头部拆分）; OwnerRegion 随 span 保存,
        if (tryPopFreeSpanLocked(ShardState, PageCount, CommitCursor, PendingSpan)) {
            Kind = PendingKind::FreeSpan;
        }
        else {
            // 路径 2: 从已有 Region 的 bump 指针分配.
            // 先试缓存的上次 bump cursor, 避免多 region shard 上的线性扫描;耗尽后回退全扫描并刷新缓存.
            RegionCursor* Cursor = ShardState.LastBumpCursor;
            if (Cursor) {
                if (const size_t AvailablePages = Cursor->ReservedPages - Cursor->NextPage; AvailablePages >= PageCount) {
                    PendingSpan.Base          = Cursor->Region.Base + Cursor->NextPage * PageSize;
                    PendingSpan.PageCount     = PageCount;
                    PendingSpan.PageSize      = PageSize;
                    PendingSpan.OwnerRegion   = Cursor;
                    PendingSpan.OwnerRegionId = Cursor->RegionId;
                    Cursor->NextPage          += PageCount;
                    CommitCursor              = Cursor;
                    Kind                      = PendingKind::BumpExisting;
                }
                else {
                    Cursor = nullptr; // 该 cursor 已耗尽, 回退全扫描
                }
            }

            if (!Cursor) {
                for (RegionCursor* It = ShardState.RegionsHead; It != nullptr; It = It->Next) {
                    if (const size_t AvailablePages = It->ReservedPages - It->NextPage; AvailablePages < PageCount) {
                        continue;
                    }

                    PendingSpan.Base          = It->Region.Base + It->NextPage * PageSize;
                    PendingSpan.PageCount     = PageCount;
                    PendingSpan.PageSize      = PageSize;
                    PendingSpan.OwnerRegion   = It;
                    PendingSpan.OwnerRegionId = It->RegionId;
                    It->NextPage              += PageCount;
                    CommitCursor              = It;
                    ShardState.LastBumpCursor = It;
                    Kind                      = PendingKind::BumpExisting;
                    break;
                }
            }
        }
    }

    if (Kind == PendingKind::None) {
        // -------- 路径 3: 新 Region -------
        const size_t RequestedBytes = PageCount * PageSize;
        const size_t ReserveBytes   = std::max(Config.SmallRegionReserveBytes, RequestedBytes);

        VirtualRegion Region = VirtualMemory::reserve(ReserveBytes, false, Config.PreferredNumaNode);
        if (!Region.isValid()) {
            return {};
        }

        // P1: RegionCursor 从元数据预算切出(独占 region, 空 region 回收时整块归还)
        const MetadataChunk CursorMemory =
            MetadataBudget::self().acquireChunk(EMetadataCategory::RegionCursor, sizeof(RegionCursor), alignof(RegionCursor));

        if (!CursorMemory.isValid()) [[unlikely]] {
            VirtualMemory::release(Region);
            return {};
        }

        RegionCursor* NewCursor  = new(CursorMemory.Base) RegionCursor{};
        NewCursor->Region        = Region;
        NewCursor->ReservedPages = Region.ReservedSize / PageSize;
        NewCursor->NextPage      = 0;
        NewCursor->CursorMemory  = CursorMemory;

        {
            std::lock_guard Lock(ShardState.Mutex);

            NewCursor->RegionId     = ShardState.NextRegionId;
            ShardState.NextRegionId += ActiveShardCount;

            // 插入索引(容量耗尽时不再视为致命失败: 释放侧经 OwnerRegion
            // 直连属主, 索引仅用于统计与防御交叉校验; 耗尽计数由
            // RegionIndex 内部维护, 供 getRegionIndexPoolStats 观察).
            const auto InsertResult = ShardState.RegionIndex.insertOrAssign(NewCursor->RegionId, NewCursor);
            IndexInserted = InsertResult == RegionIndexType::InsertResult::Inserted ||
                            InsertResult == RegionIndexType::InsertResult::Replaced;

            // 头插链表
            NewCursor->Next        = ShardState.RegionsHead;
            ShardState.RegionsHead = NewCursor;

            PendingSpan.Base          = Region.Base;
            PendingSpan.PageCount     = PageCount;
            PendingSpan.PageSize      = PageSize;
            PendingSpan.OwnerRegion   = NewCursor;
            PendingSpan.OwnerRegionId = NewCursor->RegionId;
            NewCursor->NextPage       = PageCount;
            CommitCursor              = NewCursor;
            ShardState.LastBumpCursor = NewCursor;
            Kind                      = PendingKind::BumpNew;
        }
    }

    {
        const size_t Offset = static_cast<size_t>(PendingSpan.Base - CommitCursor->Region.Base);

        if (VirtualMemory::commit(CommitCursor->Region, Offset, PendingSpan.getBytes())) {
            // F4 修复: 外借计数在锁内维护, 与 releaseSpan 锁内 fetch_sub 配对,
            // 消除"commit 成功后、计数尚未加 1"的跨锁窗口.
            {
                std::lock_guard Lock(ShardState.Mutex);
                CommitCursor->OutstandingSpans.fetch_add(1, std::memory_order_relaxed);
            }
            return PendingSpan;
        }

        // 回滚路径的插入若因 arena 耗尽抛异常, 降级为 decommit + 放弃合并, 不让异常穿透分配失败语义.
        PICTOR_TRY {
            std::lock_guard Lock(ShardState.Mutex);

            if (Kind == PendingKind::FreeSpan) {
                // 空闲 span 提交失败: 放回空闲集合（会与邻居合并）
                insertFreeSpanLocked(*CommitCursor, PendingSpan);
                return {};
            }

            // bump 路径: 只有本 span 仍是游标尾部时才能回卷
            const size_t TailPages = Offset / PageSize + PageCount;
            if (CommitCursor->NextPage == TailPages) {
                CommitCursor->NextPage = Offset / PageSize;

                if (Kind == PendingKind::BumpNew) {
                    // 新 cursor 未被其他线程继续使用: 完整移除并归还地址空间
                    if (IndexInserted) {
                        ShardState.RegionIndex.erase(CommitCursor->RegionId);
                    }

                    RegionCursor** Link = &ShardState.RegionsHead;
                    while (*Link && *Link != CommitCursor) {
                        Link = &(*Link)->Next;
                    }
                    if (*Link == CommitCursor) {
                        *Link = CommitCursor->Next;
                    }
                    CommitCursor->Next = nullptr;

                    // cursor 缓存失效: 该 cursor 已被移除
                    if (ShardState.LastBumpCursor == CommitCursor) {
                        ShardState.LastBumpCursor = nullptr;
                    }

                    VirtualMemory::release(CommitCursor->Region);
                    const MetadataChunk CursorMemory = CommitCursor->CursorMemory;
                    CommitCursor->~RegionCursor();
                    MetadataBudget::self().releaseChunk(EMetadataCategory::RegionCursor, CursorMemory);
                }
            }
            else {
                // 其他线程已继续 bump: 保留地址空间, 登记为空闲等待复用
                insertFreeSpanLocked(*CommitCursor, PendingSpan);
            }

            return {};
        }
        PICTOR_CATCH_ALL {
            (void) VirtualMemory::decommit(CommitCursor->Region, Offset, PendingSpan.getBytes());
            return {};
        }
    }
}

void PageAllocator::releaseSpan(const PageSpan &Span) noexcept {
    INFRA_MEM_BENCH_SCOPE(impl::EMemoryBenchPoint::PageAllocatorReleaseSpan);

    if (!Span.isValid() || ActiveShardCount == 0) [[unlikely]] {
        return;
    }

    Shard &ShardState = getShard(Span.OwnerRegionId);

    bool          ShouldDecommit = false;
    size_t        Offset         = 0;
    RegionCursor* Owner          = nullptr;
    RegionCursor* ReclaimCursor  = nullptr;
    {
        std::lock_guard Lock(ShardState.Mutex);

        // F3 修复: 属主 cursor 优先经索引按 RegionId 反查; 索引未命中(region
        // 已回收导致直连指针悬空, 或索引池耗尽)时, 直连指针必须落在当前活
        // region 链中才可信, 否则拒绝 —— 杜绝对已析构 cursor 解引用(UAF).
        if (RegionCursor** OwnerSlot = ShardState.RegionIndex.find(Span.OwnerRegionId)) {
            Owner = *OwnerSlot;
        }
        else {
            Owner = static_cast<RegionCursor *>(Span.OwnerRegion);
            if (!Owner) {
                return;
            }
            bool Alive = false;
            for (RegionCursor* C = ShardState.RegionsHead; C; C = C->Next) {
                if (C == Owner) {
                    Alive = true;
                    break;
                }
            }
            if (!Alive) {
                return;
            }
        }

        // 直连指针与索引不一致(被篡改/复用) → 拒绝.
        if (Owner != static_cast<RegionCursor *>(Span.OwnerRegion) ||
            !Owner->Region.isValid()) {
            return;
        }

        // L3: 整数地址运算替代跨分配单元指针相减(后者形式上为 UB), 并以
        // 减法形式校验区间, 防止 SpanBytes 乘法回绕后通过边界检查.
        const uintptr_t SpanAddress   = reinterpret_cast<uintptr_t>(Span.Base);
        const uintptr_t RegionAddress = reinterpret_cast<uintptr_t>(Owner->Region.Base);
        if (SpanAddress < RegionAddress) {
            return;
        }

        Offset = static_cast<size_t>(SpanAddress - RegionAddress);
        if (Span.PageSize != PageSize || Offset % PageSize != 0 ||
            Offset > Owner->Region.ReservedSize ||
            Span.PageCount > (Owner->Region.ReservedSize - Offset) / Span.PageSize) {
            return;
        }
        const size_t SpanBytes = Span.PageCount * Span.PageSize;

        // P4: 校验通过后扣减外借计数(与 acquire 成功路径的 fetch_add 成对).
        if (Owner->OutstandingSpans.load(std::memory_order_relaxed) > 0) {
            Owner->OutstandingSpans.fetch_sub(1, std::memory_order_relaxed);
        }

        if constexpr (MemoryCompileLazyCommit) {
            // @note: 大 span 不再"每次归还都 decommit"(churn 场景变成反复
            //        commit/decommit 的纯开销), 改为 1/2 采样; 小 span 维持
            //        1/8 采样, 兼顾内存回收与分配性能.
            const uint32_t Counter     = ShardState.DecommitCounter++;
            const bool     LargeSpan   = SpanBytes >= decommitThresholdBytes();
            const bool     Sampled     = (Counter & DecommitSampleMask) == 0;
            const bool     LargeSample = (Counter & 1) == 0;
            ShouldDecommit             = LargeSpan ? LargeSample : Sampled;
        }
    }

    // decommit 在锁外执行: 该 span 尚未进入空闲集合, 对其他线程不可见,
    // 不会与并发 acquire 的 commit 竞争.
    if (ShouldDecommit) {
        VirtualMemory::decommit(Owner->Region, Offset, Span.getBytes());
    }

    // 空闲集合插入可能因元数据预算耗尽抛异常: 本函数 noexcept,
    // 捕获后降级为 decommit + 放弃合并(损失一次 span 合并机会, 不崩溃、
    // 不穿透分配器 noexcept 释放链).
    PICTOR_TRY {
        std::lock_guard Lock(ShardState.Mutex);
        insertFreeSpanLocked(*Owner, Span);

        // P4: 空 region 回收 —— region 内无外借 span、空闲集合覆盖整 region
        //     且 bump 游标已耗尽时整块归还系统; 每 shard 至少保留一个
        //     region, 避免反复 reserve/release 抖动.
        if (Owner->OutstandingSpans.load(std::memory_order_relaxed) == 0 &&
            Owner->NextPage == Owner->ReservedPages &&
            Owner->FreeSpans.size() == 1 &&
            Owner->FreeSpans[0].Base == Owner->Region.Base &&
            Owner->FreeSpans[0].PageCount == Owner->ReservedPages &&
            (ShardState.RegionsHead != Owner || ShardState.RegionsHead->Next != nullptr)) {
            ReclaimCursor = detachRegionLocked(ShardState, Owner);
        }
    }
    PICTOR_CATCH_ALL {
        (void) VirtualMemory::decommit(Owner->Region, Offset, Span.getBytes());
    }

    // VM 释放与游标析构在锁外完成(整块 region 归还元数据预算).
    if (ReclaimCursor) {
        if (VirtualMemory::release(ReclaimCursor->Region)) {
            const MetadataChunk CursorMemory = ReclaimCursor->CursorMemory;
            ReclaimCursor->~RegionCursor();
            MetadataBudget::self().releaseChunk(EMetadataCategory::RegionCursor, CursorMemory);
        }
        else {
            // F7: OS 释放失败(地址空间仍保留) —— 重新挂回 shard 列表, 下次
            //      回收再试, 避免"游标已析构但地址空间仍占用"的永久泄漏.
            std::lock_guard Lock(ShardState.Mutex);
            ReclaimCursor->Next   = ShardState.RegionsHead;
            ShardState.RegionsHead = ReclaimCursor;
        }
    }
}

PageAllocator::RegionCursor *PageAllocator::detachRegionLocked(Shard &ShardState, RegionCursor* Cursor) noexcept {
    RegionCursor** Link = &ShardState.RegionsHead;
    while (*Link && *Link != Cursor) {
        Link = &(*Link)->Next;
    }
    if (*Link != Cursor) {
        return nullptr; // 防御: 已不在链表(不应发生)
    }
    *Link        = Cursor->Next;
    Cursor->Next = nullptr;

    ShardState.RegionIndex.erase(Cursor->RegionId);
    if (ShardState.LastBumpCursor == Cursor) {
        ShardState.LastBumpCursor = nullptr;
    }
    return Cursor;
}

double PageAllocator::toUsageRatio(const size_t Used, const size_t Capacity) noexcept {
    if (Capacity == 0) {
        return 0.0;
    }
    return static_cast<double>(Used) / static_cast<double>(Capacity);
}

size_t PageAllocator::determineShardCount() noexcept {
    const size_t Hardware = std::thread::hardware_concurrency();
    const size_t Desired  = Hardware == 0
                                ? PageAllocatorMinShardCount
                                : Hardware * PageAllocatorShardScale;
    return std::max<size_t>(1, std::min<size_t>(Desired, MaxShardCount));
}

size_t PageAllocator::decommitThresholdBytes() const noexcept {
    const size_t DynamicThreshold = std::max<size_t>(
                                                     PageAllocatorDecommitMinBytes,
                                                     Config.SmallRegionReserveBytes / PageAllocatorDecommitRegionDivisor);
    return std::max<size_t>(
                            DynamicThreshold,
                            PageSize * PageAllocatorDecommitMinPages);
}

size_t PageAllocator::selectShardIndex() const noexcept {
    if (ActiveShardCount <= 1) {
        return 0;
    }

    thread_local const size_t Hash =
        std::hash<std::thread::id>{}(std::this_thread::get_id());
    return Hash % ActiveShardCount;
}

PageAllocator::Shard &PageAllocator::getShard(uint64_t RegionId) const noexcept {
    if (ActiveShardCount <= 1) {
        return Shards[0];
    }
    return Shards[static_cast<size_t>(RegionId % ActiveShardCount)];
}

bool PageAllocator::tryPopFreeSpanLocked(
    Shard &       ShardState,
    size_t        PageCount,
    RegionCursor*&OutCursor,
    PageSpan &    OutSpan) {
    for (RegionCursor* Cursor = ShardState.RegionsHead; Cursor != nullptr; Cursor = Cursor->Next) {
        for (size_t I = 0; I < Cursor->FreeSpans.size(); ++I) {
            PageSpan &Candidate = Cursor->FreeSpans[I];
            if (Candidate.PageCount < PageCount) {
                continue;
            }

            OutSpan           = Candidate;
            OutSpan.PageCount = PageCount;

            if (Candidate.PageCount == PageCount) {
                Cursor->FreeSpans.erase(
                                        Cursor->FreeSpans.begin() + static_cast<std::ptrdiff_t>(I));
            }
            else {
                // 头部拆分: 余量留在空闲集合, 地址偏移后移
                Candidate.Base      += PageCount * Candidate.PageSize;
                Candidate.PageCount -= PageCount;
            }

            OutCursor = Cursor;
            return true;
        }
    }

    return false;
}

void PageAllocator::insertFreeSpanLocked(RegionCursor &Cursor, const PageSpan &Span) {
    auto &   FreeSpans = Cursor.FreeSpans;
    PageSpan Merged    = Span;

    // 找插入位置（按 Base 升序）
    size_t Pos = 0;
    while (Pos < FreeSpans.size() && FreeSpans[Pos].Base < Merged.Base) {
        ++Pos;
    }

    // 与前驱合并
    if (Pos > 0) {
        PageSpan &PrevSpan = FreeSpans[Pos - 1];
        if (PrevSpan.Base + PrevSpan.getBytes() == Merged.Base) {
            Merged.Base      = PrevSpan.Base;
            Merged.PageCount += PrevSpan.PageCount;
            FreeSpans.erase(
                            FreeSpans.begin() + static_cast<std::ptrdiff_t>(Pos - 1));
            --Pos;
        }
    }

    // 与后继合并
    if (Pos < FreeSpans.size()) {
        PageSpan &NextSpan = FreeSpans[Pos];
        if (Merged.Base + Merged.getBytes() == NextSpan.Base) {
            Merged.PageCount += NextSpan.PageCount;
            FreeSpans.erase(
                            FreeSpans.begin() + static_cast<std::ptrdiff_t>(Pos));
        }
    }

    FreeSpans.insert(
                     FreeSpans.begin() + static_cast<std::ptrdiff_t>(Pos),
                     Merged);
}
};
