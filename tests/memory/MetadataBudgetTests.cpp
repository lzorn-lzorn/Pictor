#include "TestFramework.h"
#include "infra/memory/MemoryAllocator.hpp"
#include "infra/memory/detail/MetadataBudget.hpp"

#include <new>
#include <vector>

namespace
{
    using namespace pictor::infra;
    using impl::MetadataBudget;
    using impl::MetadataAllocator;
    using pictor::infra::ObserverAllocator;

    constexpr size_t CategoryIndex(impl::EMetadataCategory Cat)
    {
        return static_cast<size_t>(Cat);
    }

    // P0/P1: 记账口径闭合 —— account 与 unaccount 严格成对.
    PICTOR_TEST_CASE(MetadataBudgetAccountingSymmetry)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t Baseline = Budget.getUsed(impl::EMetadataCategory::ReportScratch);

        MetadataBudget::accountAllocation(impl::EMetadataCategory::ReportScratch, 4096);
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline + 4096);

        MetadataBudget::accountDeallocation(impl::EMetadataCategory::ReportScratch, 4096);
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline);

        // 下溢钳制到 0(插桩口径错误的防御行为).
        MetadataBudget::accountDeallocation(impl::EMetadataCategory::ReportScratch, 4096);
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline);
    }

    // P1/P4: 整块 region 的分配/记账/回缩闭环.
    PICTOR_TEST_CASE(MetadataBudgetAcquireChunkRoundtrip)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t Baseline = Budget.getUsed(impl::EMetadataCategory::ReportScratch);
        const size_t BulkBaseline = Budget.getBulkChunkCount(impl::EMetadataCategory::ReportScratch);

        const impl::MetadataChunk Chunk = Budget.acquireChunk(
            impl::EMetadataCategory::ReportScratch, 4096, 64);
        PICTOR_CHECK(Chunk.isValid());
        if (!Chunk.isValid())
        {
            return;
        }
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline + 4096);
        PICTOR_CHECK_EQ(Budget.getBulkChunkCount(impl::EMetadataCategory::ReportScratch), BulkBaseline + 1);

        // 独占 region 必须满足对齐要求.
        PICTOR_CHECK(reinterpret_cast<std::uintptr_t>(Chunk.Base) % 64 == 0);

        Budget.releaseChunk(impl::EMetadataCategory::ReportScratch, Chunk);
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline);
        PICTOR_CHECK_EQ(Budget.getBulkChunkCount(impl::EMetadataCategory::ReportScratch), BulkBaseline);

        // 无效句柄是安全 no-op.
        Budget.releaseChunk(impl::EMetadataCategory::ReportScratch, {});
    }

    // P5: 门面/引擎统计接入 —— 元数据与游戏内存分账可见.
    PICTOR_TEST_CASE(MetadataBudgetStatsViaFacade)
    {
        // 先触达引擎单例: 元数据预算随引擎初始化按 AllocatorConfig 关闭配置
        // (Enforced + 默认预算), 之后两个入口的快照才有一致口径.
        (void)AllocatorFacade::getStats();

        const impl::MetadataBudgetStats FacadeStats = AllocatorFacade::getMetadataBudgetStats();
        const impl::MetadataBudgetStats EngineStats = AllocatorFacade::getStats().MetadataBudget;

        PICTOR_CHECK_EQ(FacadeStats.TotalLimit,
                        impl::MetadataBudgetDefaultCoreBudgetBytes + impl::MetadataBudgetDefaultObserverBudgetBytes);
        PICTOR_CHECK(FacadeStats.BudgetEnforced);
        PICTOR_CHECK_EQ(EngineStats.TotalUsed, FacadeStats.TotalUsed);
        PICTOR_CHECK_EQ(EngineStats.TotalLimit, FacadeStats.TotalLimit);
        PICTOR_CHECK(EngineStats.CategoryLimit[CategoryIndex(impl::EMetadataCategory::SpanPool)] > 0);
    }

    // P1: MetadataAllocator 与 STL 容器集成 —— 记账随容器生命周期闭合.
    PICTOR_TEST_CASE(MetadataAllocatorWithStlContainer)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t Baseline = Budget.getUsed(impl::EMetadataCategory::ReportScratch);
        {
            std::vector<int, MetadataAllocator<int, impl::EMetadataCategory::ReportScratch>> Values;
            for (int I = 0; I < 256; ++I)
            {
                Values.push_back(I);
            }
            PICTOR_CHECK_GT(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline);
            PICTOR_CHECK_EQ(Values.size(), std::size_t{256});
            PICTOR_CHECK_EQ(Values[255], 255);
        }
        // 析构后 deallocate 与 allocate 的记账字节严格对称 → 回到基线.
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), Baseline);
    }

    // P2: ObserverAllocator 自观测隔离 —— 监控元数据不进事件总线、不计入
    // 游戏内存统计(AllocateCount/CurrentBytes 不变).
    PICTOR_TEST_CASE(MetadataObserverAllocatorIsolation)
    {
        MemoryStatisticsObserver Stats;
        AllocatorFacade::bindMemoryStatisticsObserver(Stats);
        const MemoryStatisticsSnapshot Before = Stats.getSnapshot();
        {
            std::vector<int, ObserverAllocator<int, impl::EMetadataCategory::TrackerTimeline>> Values;
            for (int I = 0; I < 128; ++I)
            {
                Values.push_back(I);
            }
            const MemoryStatisticsSnapshot During = Stats.getSnapshot();
            PICTOR_CHECK_EQ(During.AllocateCount, Before.AllocateCount);
            PICTOR_CHECK_EQ(During.CurrentBytes, Before.CurrentBytes);
        }
        const MemoryStatisticsSnapshot After = Stats.getSnapshot();
        PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
        PICTOR_CHECK_EQ(After.AllocateCount, Before.AllocateCount);
        PICTOR_CHECK_EQ(After.CurrentBytes, Before.CurrentBytes);
    }

#if INFRA_MEM_METADATA_BUDGET_TEST_HOOKS
    // P1: 元数据 OOM 注入 —— acquire/适配器失败关闭, 注入耗尽后自动恢复.
    PICTOR_TEST_CASE(MetadataBudgetOOMInjectionFailClosed)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t RejectedBefore = Budget.getRejectedCount();
        const size_t UsedBefore = Budget.getUsed(impl::EMetadataCategory::ReportScratch);

        MetadataBudget::injectRejection(impl::EMetadataCategory::ReportScratch, 3);
        void* First = Budget.acquire(impl::EMetadataCategory::ReportScratch, 64, 16);
        void* Second = Budget.acquire(impl::EMetadataCategory::ReportScratch, 64, 16);
        void* Third = Budget.acquire(impl::EMetadataCategory::ReportScratch, 64, 16);
        PICTOR_CHECK(First == nullptr);
        PICTOR_CHECK(Second == nullptr);
        PICTOR_CHECK(Third == nullptr);

        // 注入耗尽 → 恢复正常.
        void* Fourth = Budget.acquire(impl::EMetadataCategory::ReportScratch, 64, 16);
        PICTOR_CHECK(Fourth != nullptr);
        Budget.release(impl::EMetadataCategory::ReportScratch, Fourth, 64);

        // 适配器把预算拒绝传播为 bad_alloc.
        MetadataBudget::injectRejection(impl::EMetadataCategory::ReportScratch, 1);
        bool Threw = false;
        try
        {
            std::vector<int, MetadataAllocator<int, impl::EMetadataCategory::ReportScratch>> Values;
            Values.push_back(1);
        }
        catch (const std::bad_alloc&)
        {
            Threw = true;
        }
        MetadataBudget::clearRejectionInjection();

        PICTOR_CHECK(Threw);
        PICTOR_CHECK_GT(Budget.getRejectedCount(), RejectedBefore);
        PICTOR_CHECK_EQ(Budget.getUsed(impl::EMetadataCategory::ReportScratch), UsedBefore);
    }
#endif

    // P4: dedicated 节点池缩容 —— 空闲率 100% 的 chunk 整块归还元数据预算.
    PICTOR_TEST_CASE(MetadataDedicatedNodePoolShrink)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t NodeIndex = CategoryIndex(impl::EMetadataCategory::DedicatedNode);

        // 300 个 dedicated 大对象(> 256KB) → 节点池增长到 2 个 chunk(256 节点/chunk).
        constexpr std::size_t BigSize = 300 * 1024;
        void* Blocks[300]{};
        for (void*& Block : Blocks)
        {
            Block = AllocatorFacade::allocate(BigSize, 16);
            PICTOR_CHECK(Block != nullptr);
        }

        const impl::MetadataBudgetStats Peak = Budget.getStats();
        PICTOR_CHECK_GT(Peak.CategoryUsed[NodeIndex], std::size_t{0});
        PICTOR_CHECK_GT(Peak.CategoryBulkCount[NodeIndex], std::size_t{1});

        for (void* Block : Blocks)
        {
            AllocatorFacade::deallocate(Block, BigSize, 16);
        }
        AllocatorFacade::flushDeferredFrees();

        const impl::MetadataBudgetStats After = Budget.getStats();
        // 至少一个整块 chunk 被归还: 字节与 bulk region 数都下降.
        PICTOR_CHECK(After.CategoryUsed[NodeIndex] < Peak.CategoryUsed[NodeIndex]);
        PICTOR_CHECK(After.CategoryBulkCount[NodeIndex] < Peak.CategoryBulkCount[NodeIndex]);
    }

    // P4: span 对象池缩容 —— 大对象释放风暴后整块 chunk 归还元数据预算.
    PICTOR_TEST_CASE(MetadataSpanPoolShrink)
    {
        MetadataBudget& Budget = MetadataBudget::self();
        const size_t SpanIndex = CategoryIndex(impl::EMetadataCategory::SpanPool);

        // 2KB 类: 128 块/span, 256 span/chunk → 65536 块铺满 2 个 chunk.
        constexpr std::size_t BlockSize = 2048;
        constexpr int BlockCount = 65536;
        void** Blocks = static_cast<void**>(AllocatorFacade::allocate(
            sizeof(void*) * static_cast<std::size_t>(BlockCount), 16));
        PICTOR_CHECK(Blocks != nullptr);
        if (!Blocks)
        {
            return;
        }

        for (int I = 0; I < BlockCount; ++I)
        {
            Blocks[I] = AllocatorFacade::allocate(BlockSize, 16);
        }

        const impl::MetadataBudgetStats Peak = Budget.getStats();
        PICTOR_CHECK_GT(Peak.CategoryBulkCount[SpanIndex], std::size_t{1});

        for (int I = 0; I < BlockCount; ++I)
        {
            if (Blocks[I])
            {
                AllocatorFacade::deallocate(Blocks[I], BlockSize, 16);
            }
        }
        AllocatorFacade::deallocate(Blocks, sizeof(void*) * static_cast<std::size_t>(BlockCount), 16);
        AllocatorFacade::flushDeferredFrees();

        const impl::MetadataBudgetStats After = Budget.getStats();
        // 保留的空 span(每分片 ≤ 8)必然落在同一 chunk, 另一 chunk 整块归还.
        PICTOR_CHECK(After.CategoryBulkCount[SpanIndex] < Peak.CategoryBulkCount[SpanIndex]);
        PICTOR_CHECK(After.CategoryUsed[SpanIndex] < Peak.CategoryUsed[SpanIndex]);
    }

    // P4: 页分配器空 region 回收 —— 全空闲的 64MB region 整块归还系统
    // (每 shard 至少保留一个, 避免反复 reserve 抖动).
    PICTOR_TEST_CASE(MetadataPageAllocatorEmptyRegionReclaim)
    {
        const std::size_t PageSize = AllocatorFacade::getSystemPageSize();
        const std::size_t RegionBytes = 64u * 1024u * 1024u; // SmallRegionReserveBytes 默认值
        const std::size_t RegionPages = RegionBytes / PageSize;

        const auto Before = AllocatorFacade::getVirtualMemoryStatistics().LiveReservedBytes;

        impl::PageSpan Spans[4];
        Spans[0] = AllocatorFacade::acquirePages(RegionPages);
        Spans[1] = AllocatorFacade::acquirePages(RegionPages);
        Spans[2] = AllocatorFacade::acquirePages(RegionPages);
        Spans[3] = AllocatorFacade::acquirePages(RegionPages);
        const bool AllValid = Spans[0].isValid() && Spans[1].isValid() && Spans[2].isValid() && Spans[3].isValid();
        const auto Acquired = AllocatorFacade::getVirtualMemoryStatistics().LiveReservedBytes;

        for (impl::PageSpan& Span : Spans)
        {
            AllocatorFacade::releasePages(Span);
        }
        const auto After = AllocatorFacade::getVirtualMemoryStatistics().LiveReservedBytes;

        PICTOR_CHECK(AllValid);
        if (!AllValid)
        {
            return;
        }

        // 至多复用一个既有空闲 region → 至少保留 3 个新 region 的字节.
        PICTOR_CHECK(Acquired >= Before + 3 * RegionBytes);
        // 全空闲后回收: 净保留 ≤ 1 个 region.
        PICTOR_CHECK(After <= Before + RegionBytes);
        // 相对获取峰值至少回缩 2 个 region.
        PICTOR_CHECK(After <= Acquired - 2 * RegionBytes);
    }

#if INFRA_MEM_ENABLE_DEBUG_GUARDS
    // P3: 存活映射软限降级 —— 超限后 count-only(统计口径继续精确), 防止
    // 监控元数据随活块数线性吃掉游戏内存.
    PICTOR_TEST_CASE(MetadataTrackerCountOnlyDegradation)
    {
        MemoryTracker& Tracker = MemoryTracker::global();
        Tracker.clear();
        const size_t PreviousSoftLimit = MemoryTracker::getActiveAllocationSoftLimitBytes();
        MemoryTracker::setActiveAllocationSoftLimitBytes(4096);

        AllocatorFacade::bindObserver(Tracker);

        // 512 个 32B 块: 逐块明细(~88B/条)远超 4KB 软限 → 触发降级.
        void* Blocks[512]{};
        for (void*& Block : Blocks)
        {
            Block = AllocatorFacade::allocateNoThrow(32, 16);
        }

        const MemoryTrackerStatistics MidStats = Tracker.getStatistics();
        const bool CountOnly = MidStats.CountOnlyActiveAllocations;
        PICTOR_CHECK(CountOnly);
        PICTOR_CHECK_GT(MidStats.AllocateCount, std::uint64_t{256});

        for (void* Block : Blocks)
        {
            AllocatorFacade::deallocate(Block, 32, 16);
        }
        AllocatorFacade::flushDeferredFrees();

        const MemoryTrackerStatistics EndStats = Tracker.getStatistics();
        // count-only 下统计口径仍闭合: 分配数 == 释放数, 存活字节/块归零.
        PICTOR_CHECK_EQ(EndStats.AllocateCount, EndStats.DeallocateCount);
        PICTOR_CHECK_EQ(EndStats.CurrentLiveBytes, std::size_t{0});
        PICTOR_CHECK_EQ(EndStats.CurrentLiveBlocks, std::size_t{0});

        PICTOR_CHECK(AllocatorFacade::unbindObserver(Tracker));
        MemoryTracker::setActiveAllocationSoftLimitBytes(PreviousSoftLimit);
        Tracker.clear();
    }
#endif
}
