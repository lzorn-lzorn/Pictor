// MemoryAllocatorTests.cpp — pictor::infra 内存分配器(AllocatorFacade)单元测试。
//
// 覆盖:
//   * 基础分配/释放(全 size-class + dedicated 大对象)与对齐/零填充保证;
//   * 零尺寸哨兵、非法对齐拒绝、nothrow/异常语义;
//   * Default/Transient/Persistent 生命周期变体与 reallocate 语义;
//   * 统计/泄漏观测器、帧号、预热、ThreadCache/页/虚拟内存封装;
//   * MemoryTracker 报告冲刷、STL/pmr 适配器;
//   * 多线程分配/释放竞争(无泄漏)与调试守卫构建下的错尺寸释放纠正。
//
// 全局状态说明: 分配器为进程级单例, 首个用例完成 configure; 各用例自行
// 释放全部分配, 使统计观测器的 CurrentBytes 回到 0, 保证用例间无残留。
//

#include "TestFramework.h"

#include "infra/memory/MemoryAllocator.hpp"
#include "infra/memory/detail/BootstrapAllocator.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory_resource>
#include <new>
#include <thread>
#include <vector>

using namespace pictor::infra;

namespace
{
    // 写首/末 8 字节, 触发页映射与真实提交路径.
    void touchBlock(void* Ptr, const std::size_t Size)
    {
        if (!Ptr || Size == 0)
        {
            return;
        }
        std::memset(Ptr, 0xAB, Size < 16 ? Size : 16);
        if (Size > 16)
        {
            std::memset(static_cast<char*>(Ptr) + Size - 8, 0xCD, 8);
        }
    }

    std::uintptr_t asNumber(const void* Ptr)
    {
        return reinterpret_cast<std::uintptr_t>(Ptr);
    }

    // 报告文件路径: 统一写到构建输出目录, 用完即删.
    std::string trackerReportPath(const char* Name)
    {
        return (std::filesystem::path(PictorTest::defaultOutputDir()) / Name).string();
    }
} // namespace

// ---------------------------------------------------------------- 配置与基础

PICTOR_TEST_CASE(MemoryConfigureAndPageSizes)
{
    // 首次使用前配置(进程级单例, 其余用例共享该配置).
    PICTOR_CHECK_NO_THROW(AllocatorFacade::configure(AllocatorConfig{}));

    const std::size_t SystemPage = AllocatorFacade::getSystemPageSize();
    PICTOR_CHECK(SystemPage >= 4096);
    PICTOR_CHECK_EQ(SystemPage & (SystemPage - 1), std::size_t{0});
    PICTOR_CHECK_EQ(AllocatorFacade::getPageSize(), SystemPage);
}

PICTOR_TEST_CASE(MemoryBootstrapMixedAlignment)
{
    auto& Arena = impl::BootstrapArena::self();
    for (const size_t Alignment : {64u, 256u, 4096u}) {
        PICTOR_CHECK(Arena.allocate(3, 16) != nullptr);
        void* Block = Arena.allocate(17, Alignment);
        PICTOR_CHECK(Block != nullptr);
        PICTOR_CHECK_EQ(asNumber(Block) % Alignment, std::uintptr_t{0});
    }
    PICTOR_CHECK(Arena.allocate(SIZE_MAX, 64) == nullptr);
}

PICTOR_TEST_CASE(MemoryAllocateDeallocateAcrossSizes)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    const std::size_t Sizes[] = {8, 16, 24, 40, 64, 128, 256, 1024, 4096, 16384,
                                 65536, 262144, 300 * 1024, 1024 * 1024};
    for (const std::size_t Size : Sizes)
    {
        void* Ptr = AllocatorFacade::allocate(Size, 16);
        PICTOR_CHECK(Ptr != nullptr);
        if (!Ptr)
        {
            continue;
        }
        touchBlock(Ptr, Size);
        AllocatorFacade::deallocate(Ptr, Size, 16);
    }

    const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
    PICTOR_CHECK_EQ(Snap.AllocateCount, Snap.DeallocateCount);
    PICTOR_CHECK_EQ(Snap.CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryAlignmentGuarantees)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    const std::size_t Alignments[] = {8, 16, 32, 64, 128, 256, 512, 1024, 4096, 8192};
    for (const std::size_t Align : Alignments)
    {
        void* Ptr = AllocatorFacade::allocate(128, Align);
        PICTOR_CHECK(Ptr != nullptr);
        if (!Ptr)
        {
            continue;
        }
        PICTOR_CHECK_EQ(asNumber(Ptr) % Align, std::uintptr_t{0});
        touchBlock(Ptr, 128);
        AllocatorFacade::deallocate(Ptr, 128, Align);
    }

    PICTOR_CHECK_EQ(Stats.getSnapshot().CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryZeroMemoryFill)
{
    constexpr std::size_t Size = 512;
    void* Ptr = AllocatorFacade::allocate(Size, 16, 0, /*ZeroMemory=*/true);
    PICTOR_CHECK(Ptr != nullptr);
    if (!Ptr)
    {
        return;
    }

    bool AllZero = true;
    const auto* Bytes = static_cast<const unsigned char*>(Ptr);
    for (std::size_t I = 0; I < Size; ++I)
    {
        if (Bytes[I] != 0)
        {
            AllZero = false;
            break;
        }
    }
    PICTOR_CHECK(AllZero);
    AllocatorFacade::deallocate(Ptr, Size, 16);
}

PICTOR_TEST_CASE(MemoryZeroSizeSentinel)
{
    void* Sentinel = AllocatorFacade::allocate(0);
    PICTOR_CHECK(Sentinel != nullptr);
    // 释放哨兵必须是安全 no-op(不会被当普通指针反查).
    PICTOR_CHECK_NO_THROW(AllocatorFacade::deallocate(Sentinel, 0));

    void* Normal = AllocatorFacade::allocate(8);
    PICTOR_CHECK(Normal != nullptr);
    if (Normal)
    {
        AllocatorFacade::deallocate(Normal, 8);
    }
}

PICTOR_TEST_CASE(MemoryInvalidAlignmentRejected)
{
    // 非 2 的幂对齐: nothrow 返回 nullptr.
    PICTOR_CHECK_EQ(AllocatorFacade::allocateNoThrow(64, 24), nullptr);
    PICTOR_CHECK_EQ(AllocatorFacade::allocateNoThrow(64, 3), nullptr);

    // 非 nothrow 路径抛 bad_alloc(validateRequest 失败视为分配失败).
    PICTOR_CHECK_THROWS((void)AllocatorFacade::allocate(64, 24), std::bad_alloc);
}

// ---------------------------------------------------------------- 生命周期

PICTOR_TEST_CASE(MemoryLifetimeVariants)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    const std::size_t Sizes[] = {64, 1024, 65536, 300 * 1024};
    for (const std::size_t Size : Sizes)
    {
        void* T = AllocatorFacade::allocateTransient(Size, 16);
        PICTOR_CHECK(T != nullptr);
        if (T)
        {
            touchBlock(T, Size);
            AllocatorFacade::deallocateTransient(T, Size, 16);
        }

        void* P = AllocatorFacade::allocatePersistent(Size, 16);
        PICTOR_CHECK(P != nullptr);
        if (P)
        {
            touchBlock(P, Size);
            AllocatorFacade::deallocatePersistent(P, Size, 16);
        }
    }

    PICTOR_CHECK_EQ(Stats.getSnapshot().CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryReallocateSemantics)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    // nullptr + 非零新尺寸 == allocate.
    void* Fresh = AllocatorFacade::reallocate(nullptr, 0, 64, 16);
    PICTOR_CHECK(Fresh != nullptr);
    if (Fresh)
    {
        AllocatorFacade::deallocate(Fresh, 64, 16);
    }

    // @note 观测器开启时，同类扩容也需要完整计量。
    void* InPlace = AllocatorFacade::allocate(33, 8);
    PICTOR_CHECK(InPlace != nullptr);
    if (InPlace)
    {
        std::memset(InPlace, 0x31, 33);
        void* Resized = AllocatorFacade::reallocate(InPlace, 33, 40, 8);
        PICTOR_CHECK_EQ(static_cast<unsigned char*>(Resized)[32], 0x31);
        AllocatorFacade::deallocate(Resized, 40, 8);
    }

    // 跨类增长: 拷贝 min(Old, New) 字节, 旧块释放.
    void* Grown = AllocatorFacade::allocate(16, 8);
    PICTOR_CHECK(Grown != nullptr);
    if (Grown)
    {
        const unsigned char Pattern[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                           0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
        std::memcpy(Grown, Pattern, sizeof(Pattern));

        void* Big = AllocatorFacade::reallocate(Grown, 16, 4096, 8);
        PICTOR_CHECK(Big != nullptr);
        if (Big)
        {
            PICTOR_CHECK_EQ(std::memcmp(Big, Pattern, sizeof(Pattern)), 0);
            AllocatorFacade::deallocate(Big, 4096, 8);
        }
    }

    // 新尺寸 0 == 释放后返回 nullptr.
    void* Vanishing = AllocatorFacade::allocate(64, 8);
    PICTOR_CHECK(Vanishing != nullptr);
    if (Vanishing)
    {
        PICTOR_CHECK_EQ(AllocatorFacade::reallocate(Vanishing, 64, 0, 8), nullptr);
    }

    PICTOR_CHECK_EQ(Stats.getSnapshot().CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

// ---------------------------------------------------------------- 观测

PICTOR_TEST_CASE(MemoryStatisticsObserverCounts)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    constexpr int BlockCount = 128;
    {
        // 注意: 全局 new 覆盖开启后, 本容器自身的分配也计入统计,
        // 因此最终快照必须在容器析构(其缓冲区释放事件入账)之后读取.
        std::vector<std::pair<void*, std::size_t>> Blocks;
        Blocks.reserve(BlockCount);
        for (int I = 0; I < BlockCount; ++I)
        {
            const std::size_t Size = 96 + static_cast<std::size_t>(I % 4) * 8;
            Blocks.emplace_back(AllocatorFacade::allocate(Size, 16), Size);
        }

        const MemoryStatisticsSnapshot Mid = Stats.getSnapshot();
        PICTOR_CHECK(Mid.AllocateCount >= static_cast<std::uint64_t>(BlockCount));
        PICTOR_CHECK(Mid.CurrentBytes >= 96 * BlockCount);

        for (const auto& [Ptr, Size] : Blocks)
        {
            AllocatorFacade::deallocate(Ptr, Size, 16);
        }
    }

    const MemoryStatisticsSnapshot End = Stats.getSnapshot();
    PICTOR_CHECK_EQ(End.AllocateCount, End.DeallocateCount);
    PICTOR_CHECK_EQ(End.CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryLeakDetectorTracksLiveAllocations)
{
    MemoryLeakDetectorObserver Leaks;
    AllocatorFacade::bindLeakDetectorObserver(Leaks);

    PICTOR_CHECK(Leaks.isEmpty());
    void* A = AllocatorFacade::allocate(256, 16);
    void* B = AllocatorFacade::allocate(512, 16);
    PICTOR_CHECK(A != nullptr && B != nullptr);
    PICTOR_CHECK(!Leaks.isEmpty());
    PICTOR_CHECK_EQ(Leaks.getLeakCount(), std::size_t{2});

    AllocatorFacade::deallocate(A, 256, 16);
    PICTOR_CHECK_EQ(Leaks.getLeakCount(), std::size_t{1});
    AllocatorFacade::deallocate(B, 512, 16);
    PICTOR_CHECK(Leaks.isEmpty());

    PICTOR_CHECK(AllocatorFacade::unbindObserver(Leaks));
}

PICTOR_TEST_CASE(MemoryFrameTracking)
{
    AllocatorFacade::setCurrentFrame(42);
    PICTOR_CHECK_EQ(AllocatorFacade::getCurrentFrame(), std::uint32_t{42});
    AllocatorFacade::setCurrentFrame(0);
}

PICTOR_TEST_CASE(MemoryPrewarmReturnsRequestedCount)
{
    MemoryPrewarmRequest Request;
    Request.Size    = 256;
    Request.Alignment = 16;
    Request.Count   = 32;
    Request.Lifetime = AllocationLifetime::Transient;
    PICTOR_CHECK_EQ(AllocatorFacade::prewarm({Request}), std::size_t{32});

    MemoryPrewarmRequest Empty;
    Empty.Size  = 0;
    Empty.Count = 16;
    PICTOR_CHECK_EQ(AllocatorFacade::prewarm({Empty}), std::size_t{0});
}

// ---------------------------------------------------------------- 预热(warmup)
// 验证"启动期慢初始化 → 运行期零冷启动": 预热后同一 class 的首次分配即命中
// 线程缓存, 不再触发中央池取块(也就没有建 span/mmap/页表注册的开销).

PICTOR_TEST_CASE(MemoryWarmupEliminatesColdCentralFetch)
{
    // 先冲刷当前线程缓存, 使 prefill 一定能填进去(不受此前用例残留影响).
    AllocatorFacade::flushCurrentThreadCache();

    AllocatorWarmupPlan Plan;
    Plan.Sizes                = {64, 4096};
    Plan.SpansPerShard        = 1;
    Plan.MaxWarmupBytes       = 64 * 1024 * 1024;
    Plan.BlocksPerThreadCache = 32;

    const AllocatorWarmupResult Warm = AllocatorFacade::warmup(Plan);
    // 首次预热会创建 span; 若此前已预热过(如 --repeat)则只剩预填, 属预期.
    PICTOR_CHECK(Warm.SpansCreated > 0 || Warm.BlocksFilled > 0);
    PICTOR_CHECK(Warm.BlocksFilled > 0);

    // 绑定统计观察者后, 稳态复用循环应零 CentralFetch(预热块全部命中).
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);
    const MemoryStatisticsSnapshot Before = Stats.getSnapshot();

    // @note 循环次数必须小于预填块数: 守卫+UAF 构建下 free 会进入 quarantine
    //       (而不是回 freelist), 循环过多次会把预填块耗尽, 届时 fetch 属预期.
    for (int Round = 0; Round < 16; ++Round)
    {
        void* Ptr = AllocatorFacade::allocate(64, 16);
        PICTOR_CHECK(Ptr != nullptr);
        if (Ptr)
        {
            AllocatorFacade::deallocate(Ptr, 64, 16);
        }
    }

    const MemoryStatisticsSnapshot AfterWarm = Stats.getSnapshot();
    PICTOR_CHECK_EQ(AfterWarm.CentralFetchCount - Before.CentralFetchCount, std::uint64_t{0});

    // 对照组: 冲刷线程缓存后再分配同一 class, 必然重新走中央池取块,
    // 证明上面的 0 是"真的命中", 而不是统计不到.
    AllocatorFacade::flushCurrentThreadCache();
    const MemoryStatisticsSnapshot BeforeCold = Stats.getSnapshot();
    void* Cold = AllocatorFacade::allocate(64, 16);
    PICTOR_CHECK(Cold != nullptr);
    const MemoryStatisticsSnapshot AfterCold = Stats.getSnapshot();
    PICTOR_CHECK_GT(AfterCold.CentralFetchCount - BeforeCold.CentralFetchCount, std::uint64_t{0});

    if (Cold)
    {
        AllocatorFacade::deallocate(Cold, 64, 16);
    }
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryWarmupIsIdempotentAndBounded)
{
    AllocatorWarmupPlan Plan;
    Plan.Sizes                = {512};
    Plan.SpansPerShard        = 2;
    Plan.BlocksPerThreadCache = 8;

    const AllocatorWarmupResult First = AllocatorFacade::warmup(Plan);
    const AllocatorWarmupResult Second = AllocatorFacade::warmup(Plan);
    // 重复调用不再叠加预填(幂等): 第二次的 BlocksFilled 为 0.
    PICTOR_CHECK_EQ(Second.BlocksFilled, std::size_t{0});
    // 两次调用的 span 创建数量一致(第二次不再新建).
    PICTOR_CHECK_EQ(Second.SpansCreated, std::size_t{0});
    PICTOR_CHECK(First.SpansCreated >= Second.SpansCreated);

    // 预算为 0 表示不限制; 给一个极小预算时不应创建任何 span.
    AllocatorWarmupPlan Tiny;
    Tiny.Sizes            = {65536};
    Tiny.SpansPerShard    = 1;
    Tiny.MaxWarmupBytes   = 1;
    const AllocatorWarmupResult Bounded = AllocatorFacade::warmup(Tiny);
    PICTOR_CHECK_EQ(Bounded.SpansCreated, std::size_t{0});
}

// ---------------------------------------------------------------- 内部系统封装

PICTOR_TEST_CASE(MemoryThreadCacheWrappers)
{
    std::vector<void*> Blocks;
    for (int I = 0; I < 64; ++I)
    {
        Blocks.push_back(AllocatorFacade::allocate(128, 16));
    }
    // 无缓存时为 0, 有缓存时 >= 0(计数查询不创建缓存).
    PICTOR_CHECK(AllocatorFacade::getCurrentThreadCacheBytes() >= 0);
    PICTOR_CHECK(AllocatorFacade::getCurrentThreadCacheDeferredBytes() >= 0);

    PICTOR_CHECK_NO_THROW(AllocatorFacade::flushCurrentThreadCache());
    for (void* Ptr : Blocks)
    {
        AllocatorFacade::deallocate(Ptr, 128, 16);
    }
}

PICTOR_TEST_CASE(MemoryPageAllocatorWrappers)
{
    const std::size_t PageSize = AllocatorFacade::getPageSize();
    impl::PageSpan Span = AllocatorFacade::acquirePages(2);
    PICTOR_CHECK(Span.isValid());
    if (Span.isValid())
    {
        PICTOR_CHECK_EQ(Span.getBytes(), 2 * PageSize);
        PICTOR_CHECK_EQ(asNumber(Span.Base) % PageSize, std::uintptr_t{0});
        touchBlock(Span.Base, Span.getBytes());
        AllocatorFacade::releasePages(Span);
    }

    // 页映射/span 池统计必须可读.
    const impl::CentralPool::PageToSpanPoolStats Stats = AllocatorFacade::getCentralPoolStats();
    PICTOR_CHECK(Stats.SpanObjectsAllocated >= 0);
}

PICTOR_TEST_CASE(MemoryVirtualMemoryWrappers)
{
    const std::size_t PageSize = AllocatorFacade::getSystemPageSize();

    impl::VirtualRegion Region = AllocatorFacade::reserveVirtualRegion(64 * 1024, false, -1);
    PICTOR_CHECK(Region.isValid());
    if (!Region.isValid())
    {
        return;
    }

    PICTOR_CHECK(AllocatorFacade::commitVirtualMemory(Region, 0, PageSize));
    *static_cast<volatile std::uint64_t*>(static_cast<void*>(Region.Base)) = 42;
    PICTOR_CHECK(AllocatorFacade::decommitVirtualMemory(Region, 0, PageSize));

    AllocatorFacade::releaseVirtualRegion(Region);
    PICTOR_CHECK(!Region.isValid());
}

PICTOR_TEST_CASE(MemoryTrackerReportFlush)
{
    MemoryEvent Event;
    Event.Type      = MemoryEventType::Allocate;
    Event.UserPtr   = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1000));
    Event.Size      = 64;
    Event.Alignment = 16;
    Event.Timestamp = 123;
    PICTOR_CHECK_NO_THROW(AllocatorFacade::trackMemoryEvent(Event));

    const std::string Path = trackerReportPath("memory_tracker_report.json");
    PICTOR_CHECK(AllocatorFacade::flushMemoryTrackerReport(Path));

    std::ifstream Input(Path, std::ios::binary);
    PICTOR_CHECK(Input.good());
    if (Input)
    {
        std::string Text((std::istreambuf_iterator<char>(Input)), std::istreambuf_iterator<char>());
        PICTOR_CHECK(Text.find("\"statistics\"") != std::string::npos);
        PICTOR_CHECK(Text.find("\"allocateCount\"") != std::string::npos);
    }
    std::error_code Ec;
    std::filesystem::remove(Path, Ec);
}

// ---------------------------------------------------------------- 适配器

PICTOR_TEST_CASE(MemoryEngineAllocatorWithStlContainer)
{
    std::vector<int, EngineAllocator<int>> Values;
    for (int I = 0; I < 10000; ++I)
    {
        Values.push_back(I);
    }
    PICTOR_CHECK_EQ(Values.size(), std::size_t{10000});
    PICTOR_CHECK_EQ(Values.back(), 9999);
}

PICTOR_TEST_CASE(MemoryUsableSizeAndAllocateAtLeast)
{
    // usable size 语义: 返回容量不小于请求(Release 为 size class 容量,
    // 守卫构建为 header 记录的精确请求尺寸), 且按返回容量释放安全.
    constexpr std::size_t Request = 100;
    void* Ptr = AllocatorFacade::allocate(Request, 16);
    PICTOR_CHECK(Ptr != nullptr);
    if (Ptr)
    {
        const std::size_t Usable = AllocatorFacade::getAllocationUsableSize(Ptr);
        PICTOR_CHECK(Usable >= Request);
        // 报告的容量必须可安全写入.
        std::memset(Ptr, 0x5A, Usable);
        AllocatorFacade::deallocate(Ptr, Usable, 16);
    }

    // C++23 allocate_at_least: 报告的 count 容量可写入, 并按 count 释放
    // (模拟容器使用 allocate_at_least 后的实际归还路径).
    EngineAllocator<std::uint64_t> Alloc;
    const auto Result = Alloc.allocate_at_least(13);
    PICTOR_CHECK(Result.ptr != nullptr);
    PICTOR_CHECK(Result.count >= 13);
    if (Result.ptr)
    {
        for (std::size_t I = 0; I < Result.count; ++I)
        {
            Result.ptr[I] = 0xDEADBEEF;
        }
        Alloc.deallocate(Result.ptr, Result.count);
    }

    // 未知指针: usable size 为 0(无副作用).
    PICTOR_CHECK_EQ(
        AllocatorFacade::getAllocationUsableSize(reinterpret_cast<void *>(std::uintptr_t{0x1234})),
        std::size_t{0});
    PICTOR_CHECK_EQ(AllocatorFacade::getAllocationUsableSize(nullptr), std::size_t{0});
}

PICTOR_TEST_CASE(MemoryEngineMemoryResourceWithPmrContainer)
{
    EngineMemoryResource Resource;
    std::pmr::vector<int> Values(4096, &Resource);
    for (int I = 0; I < 4096; ++I)
    {
        Values[static_cast<std::size_t>(I)] = I;
    }
    PICTOR_CHECK_EQ(Values.size(), std::size_t{4096});
    PICTOR_CHECK_EQ(Values[4095], 4095);
}

// ---------------------------------------------------------------- 多线程

PICTOR_TEST_CASE(MemoryMultithreadedChurnNoLeak)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    constexpr int ThreadCount = 8;
    constexpr int Iterations  = 5000;
    std::atomic<bool> Ok{true};
    {
        // Threads 容器自身的分配计入统计: 作用域化, 使其析构事件在快照前入账.
        std::vector<std::thread> Threads;
        Threads.reserve(ThreadCount);

        for (int T = 0; T < ThreadCount; ++T)
        {
            Threads.emplace_back([T, &Ok]() {
                const std::size_t Sizes[] = {16, 64, 256, 1024, 4096, 65536, 300 * 1024};
                for (int I = 0; I < Iterations; ++I)
                {
                    const std::size_t Size  = Sizes[(I + T) % 7];
                    const std::size_t Align = (I % 3 == 0) ? 64 : 16;
                    void* Ptr = AllocatorFacade::allocate(Size, Align);
                    if (!Ptr)
                    {
                        Ok = false;
                        return;
                    }
                    if (asNumber(Ptr) % Align != 0)
                    {
                        Ok = false;
                    }
                    touchBlock(Ptr, Size);
                    AllocatorFacade::deallocate(Ptr, Size, Align);
                }
                AllocatorFacade::onThreadExit();
            });
        }
        for (std::thread& Thread : Threads)
        {
            Thread.join();
        }
    }

    PICTOR_CHECK(Ok.load());
    const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
    PICTOR_CHECK_EQ(Snap.AllocateCount, Snap.DeallocateCount);
    PICTOR_CHECK_EQ(Snap.CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

// ---------------------------------------------------------------- 调试守卫构建

// 仅在调试守卫 + UAF 检测构建中生效: 验证"调用方对 dedicated 块传入错误的
// 小尺寸"时, 释放路径经页映射反查未命中回退 dedicated 表, 正确释放且无泄漏.
#if INFRA_MEM_ENABLE_DEBUG_GUARDS && INFRA_MEM_ENABLE_UAF_DETECTION
PICTOR_TEST_CASE(MemoryDedicatedWrongSizeDeallocInDebugBuild)
{
    MemoryStatisticsObserver Stats;
    MemoryLeakDetectorObserver Leaks;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);
    AllocatorFacade::bindLeakDetectorObserver(Leaks);

    constexpr std::size_t BigSize = 300 * 1024;
    void* Big = AllocatorFacade::allocate(BigSize, 16);
    PICTOR_CHECK(Big != nullptr);
    if (Big)
    {
        // 故意传入错误的小尺寸描述符.
        AllocatorFacade::deallocate(Big, 64, 16);
        AllocatorFacade::flushDeferredFrees();

        PICTOR_CHECK(Leaks.isEmpty());
        PICTOR_CHECK_EQ(Stats.getSnapshot().CurrentBytes, std::size_t{0});
    }

    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Leaks));
}
#endif

// ---------------------------------------------------------------- 调试守卫构建
// (M1 修复验证: 二次释放被拒绝并广播 DoubleFree 事件, 不再把同一地址二次
//  压入 freelist 造成重复分发; H2 修复验证: realloc 对已释放指针/虚报旧尺寸
//  失败关闭)

#if INFRA_MEM_ENABLE_DEBUG_GUARDS
PICTOR_TEST_CASE(MemoryDoubleFreeRejectedInGuardBuild)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    void* Ptr = AllocatorFacade::allocate(64, 16);
    PICTOR_CHECK(Ptr != nullptr);
    if (Ptr)
    {
        AllocatorFacade::deallocate(Ptr, 64, 16);
        // 二次释放: destroyLayout 已把 header Magic 置零, 引擎拒绝再次归还
        // 并广播 DoubleFree 事件(否则同一地址会二次进入 freelist).
        AllocatorFacade::deallocate(Ptr, 64, 16);
        AllocatorFacade::flushDeferredFrees();

        const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
        PICTOR_CHECK_EQ(Snap.DoubleFreeCount, std::uint64_t{1});
    }

    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryReallocValidationInGuardBuild)
{
    // H2: 已释放指针的 realloc 原地路径被拒绝(不再"原地成功"返回悬空指针).
    void* Ptr = AllocatorFacade::allocate(64, 16);
    PICTOR_CHECK(Ptr != nullptr);
    if (Ptr)
    {
        AllocatorFacade::deallocate(Ptr, 64, 16);
        PICTOR_CHECK_EQ(AllocatorFacade::reallocate(Ptr, 64, 96, 16, 0, true), nullptr);

        // H2: 虚报 OldSize(超出分配时记录的真实请求尺寸)被拒绝,
        // 防止跨类路径 memcpy 越界读旧块.
        void* Live = AllocatorFacade::allocate(64, 16);
        PICTOR_CHECK(Live != nullptr);
        if (Live)
        {
            PICTOR_CHECK_EQ(AllocatorFacade::reallocate(Live, 64 * 1024, 96, 16, 0, true), nullptr);
            AllocatorFacade::deallocate(Live, 64, 16);
        }
    }

    AllocatorFacade::flushDeferredFrees();
}
#endif

// ---------------------------------------------------------------- 健壮性
// (P0-2 修复验证: 释放路径经页表反查真实归属, 错尺寸释放不再污染/泄漏)

PICTOR_TEST_CASE(MemoryWrongSizeDeallocIsSafe)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    // 小对象 + 错误的【小】尺寸: 反查真实 class 归还, 无跨类污染.
    void* A = AllocatorFacade::allocate(24, 16);
    PICTOR_CHECK(A != nullptr);
    if (A)
    {
        AllocatorFacade::deallocate(A, 64, 16); // 错尺寸
    }

    // 小对象 + 错误的【大】尺寸(>256KB, 会把布局判为 dedicated):
    // 页表反查命中后仍按小对象归还, 无泄漏.
    void* B = AllocatorFacade::allocate(128, 16);
    PICTOR_CHECK(B != nullptr);
    if (B)
    {
        AllocatorFacade::deallocate(B, 1024 * 1024, 16);
    }

    // 小对象 + 错误的【对齐】(>16, 布局判为 dedicated): 同上.
    void* C = AllocatorFacade::allocate(512, 16);
    PICTOR_CHECK(C != nullptr);
    if (C)
    {
        AllocatorFacade::deallocate(C, 512, 4096);
    }

    // 小对象 + 非法对齐(非 2 的幂): 页表反查优先, 仍能正确归还.
    void* D = AllocatorFacade::allocate(256, 16);
    PICTOR_CHECK(D != nullptr);
    if (D)
    {
        AllocatorFacade::deallocate(D, 256, 24);
    }

    // dedicated 大对象 + 错误的小尺寸/对齐: dedicated 表按指针反查归还.
    void* E = AllocatorFacade::allocate(300 * 1024, 64);
    PICTOR_CHECK(E != nullptr);
    if (E)
    {
        AllocatorFacade::deallocate(E, 64, 16);
    }

    // Transient dedicated(>256KB) + 错误尺寸: dedicated 表按指针反查,
    // 释放事件以 Record.RequestedSize 计账, 统计精确平衡.
    void* F = AllocatorFacade::allocateTransient(300 * 1024, 16);
    PICTOR_CHECK(F != nullptr);
    if (F)
    {
        AllocatorFacade::deallocateTransient(F, 32, 16);
    }

    AllocatorFacade::flushDeferredFrees();

    const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
    PICTOR_CHECK_EQ(Snap.AllocateCount, Snap.DeallocateCount);
    PICTOR_CHECK_EQ(Snap.CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryDeallocateUnknownInterop)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    // 小对象无尺寸释放.
    void* A = AllocatorFacade::allocate(96, 16);
    PICTOR_CHECK(A != nullptr);
    if (A)
    {
        AllocatorFacade::deallocateUnknown(A);
    }

    // 大对象无尺寸释放.
    void* B = AllocatorFacade::allocate(512 * 1024, 16);
    PICTOR_CHECK(B != nullptr);
    if (B)
    {
        AllocatorFacade::deallocateUnknown(B);
    }

    // 零尺寸哨兵与 nullptr 安全 no-op.
    void* Sentinel = AllocatorFacade::allocate(0);
    PICTOR_CHECK(Sentinel != nullptr);
    PICTOR_CHECK_NO_THROW(AllocatorFacade::deallocateUnknown(Sentinel));
    PICTOR_CHECK_NO_THROW(AllocatorFacade::deallocateUnknown(nullptr));

    AllocatorFacade::flushDeferredFrees();
    const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
    PICTOR_CHECK_EQ(Snap.AllocateCount, Snap.DeallocateCount);
    PICTOR_CHECK_EQ(Snap.CurrentBytes, std::size_t{0});
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryAlignmentCapRejected)
{
    // 对齐上限 1MB: 超限按分配失败处理(拒绝而非预留 1GB+ 地址空间).
    PICTOR_CHECK_EQ(AllocatorFacade::allocateNoThrow(64, 2 * 1024 * 1024), nullptr);
    PICTOR_CHECK_EQ(AllocatorFacade::allocateNoThrow(64, 16 * 1024 * 1024), nullptr);
    PICTOR_CHECK_THROWS((void)AllocatorFacade::allocate(64, 2 * 1024 * 1024), std::bad_alloc);

    // 上限内(1MB)合法.
    void* P = AllocatorFacade::allocateNoThrow(64, 1024 * 1024);
    PICTOR_CHECK(P != nullptr);
    if (P)
    {
        PICTOR_CHECK_EQ(asNumber(P) % (1024 * 1024), std::uintptr_t{0});
        AllocatorFacade::deallocate(P, 64, 1024 * 1024);
    }
}

PICTOR_TEST_CASE(MemoryMultithreadedWrongSizeChurnNoCorruption)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    constexpr int ThreadCount = 4;
    constexpr int Iterations  = 3000;
    std::atomic<bool> Ok{true};
    {
        // Threads 容器自身的分配计入统计: 作用域化, 使其析构事件在快照前入账.
        std::vector<std::thread> Threads;
        Threads.reserve(ThreadCount);

        for (int T = 0; T < ThreadCount; ++T)
        {
            Threads.emplace_back([T, &Ok]() {
                const std::size_t Sizes[] = {16, 64, 256, 1024, 4096, 300 * 1024};
                const std::size_t Wrongs[] = {8, 128, 2048, 1024 * 1024};
                for (int I = 0; I < Iterations; ++I)
                {
                    const std::size_t Size  = Sizes[(I + T) % 6];
                    const std::size_t Align = (I % 3 == 0) ? 64 : 16;
                    void* Ptr = AllocatorFacade::allocate(Size, Align);
                    if (!Ptr)
                    {
                        Ok = false;
                        return;
                    }
                    touchBlock(Ptr, Size);

                    // 一半概率用错误尺寸/对齐释放(覆盖页表反查与 dedicated 反查).
                    if ((I % 2) == 0)
                    {
                        AllocatorFacade::deallocate(Ptr, Size, Align);
                    }
                    else
                    {
                        AllocatorFacade::deallocate(Ptr, Wrongs[I % 4], 16);
                    }
                }
                AllocatorFacade::onThreadExit();
            });
        }
        for (std::thread& Thread : Threads)
        {
            Thread.join();
        }
    }

    PICTOR_CHECK(Ok.load());
    AllocatorFacade::flushDeferredFrees();
    // @note: 只断言事件数平衡与无崩溃/无破坏. 小对象按错误尺寸释放时,
    //       Release 构建无 header 可回填真实尺寸, 释放事件的计账字节为
    //       调用方尺寸(近似值), CurrentBytes 不作精确断言.
    const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
    PICTOR_CHECK_EQ(Snap.AllocateCount, Snap.DeallocateCount);
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

// ---------------------------------------------------------------- 页分配器
// (P0-5 修复验证: 属主 region 经 OwnerRegion 直连, 归还/合并/再分配闭环)

PICTOR_TEST_CASE(MemoryPageAllocatorReleaseReacquireChurn)
{
    impl::PageSpan Spans[4];

    for (std::size_t I = 0; I < 4; ++I)
    {
        Spans[I] = AllocatorFacade::acquirePages(1 + I);
        PICTOR_CHECK(Spans[I].isValid());
        if (Spans[I].isValid())
        {
            touchBlock(Spans[I].Base, Spans[I].getBytes());
        }
    }

    // 乱序归还(触发空闲合并与 OwnerRegion 路由).
    AllocatorFacade::releasePages(Spans[2]);
    AllocatorFacade::releasePages(Spans[0]);
    AllocatorFacade::releasePages(Spans[3]);
    AllocatorFacade::releasePages(Spans[1]);

    // 再分配: 应能复用空闲 span(含合并路径).
    for (std::size_t I = 0; I < 4; ++I)
    {
        impl::PageSpan Again = AllocatorFacade::acquirePages(1 + I);
        PICTOR_CHECK(Again.isValid());
        if (Again.isValid())
        {
            touchBlock(Again.Base, Again.getBytes());
            AllocatorFacade::releasePages(Again);
        }
    }
}

#if INFRA_MEM_OVERRIDE_GLOBAL_NEW
// ---------------------------------------------------------------- 全局 new
// (P1-11 修复验证: 覆盖层与分配器/测试框架互操作正常)

struct alignas(64) OverAlignedPod
{
    std::uint64_t Values[4] = {1, 2, 3, 4};
};

PICTOR_TEST_CASE(MemoryGlobalNewDeleteOverride)
{
    void* First = ::operator new(0);
    void* Second = ::operator new(0);
    PICTOR_CHECK(First != Second);
    ::operator delete(First);
    ::operator delete(Second);

    // 普通 new/delete 往返.
    int* A = new int(42);
    PICTOR_CHECK(A != nullptr);
    PICTOR_CHECK_EQ(*A, 42);
    delete A;

    // 数组 new/delete[] 往返.
    char* B = new char[128];
    PICTOR_CHECK(B != nullptr);
    std::memset(B, 0x5A, 128);
    delete[] B;

    // 对齐 new/delete(alignas 64)往返.
    OverAlignedPod* C = new OverAlignedPod();
    PICTOR_CHECK(C != nullptr);
    PICTOR_CHECK_EQ(asNumber(C) % 64, std::uintptr_t{0});
    PICTOR_CHECK_EQ(C->Values[3], std::uint64_t{4});
    delete C;

    // nothrow 变体.
    int* D = new (std::nothrow) int(7);
    PICTOR_CHECK(D != nullptr);
    if (D)
    {
        PICTOR_CHECK_EQ(*D, 7);
        ::operator delete(D, std::nothrow);
    }
}
#endif

// ---------------------------------------------------------------- 调试守卫
// (P0-4 修复验证: 原地 realloc 同步 header, 不再产生假 GuardCorruption/UAF)

#if INFRA_MEM_ENABLE_DEBUG_GUARDS && INFRA_MEM_ENABLE_UAF_DETECTION
PICTOR_TEST_CASE(MemoryReallocGuardedClassBoundary)
{
    void* Original = AllocatorFacade::allocate(513, 8);
    std::memset(Original, 0x5C, 513);
    void* Resized = AllocatorFacade::reallocate(Original, 513, 640, 8);
    PICTOR_CHECK(Resized != Original);
    PICTOR_CHECK_EQ(static_cast<unsigned char*>(Resized)[512], 0x5C);
    AllocatorFacade::deallocate(Resized, 640, 8);
}

PICTOR_TEST_CASE(MemoryObservedReallocGuardConsistency)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    // @note 即使同类扩容发生搬移，数据与守卫也应保持一致。
    void* Ptr = AllocatorFacade::allocate(33, 8);
    PICTOR_CHECK(Ptr != nullptr);
    if (Ptr)
    {
        std::memset(Ptr, 0xAB, 33);

        void* Resized = AllocatorFacade::reallocate(Ptr, 33, 40, 8);
        PICTOR_CHECK_EQ(static_cast<unsigned char*>(Resized)[32], 0xAB);

        // 按新尺寸写入并释放: 不应产生假 GuardCorruption / UseAfterFree.
        std::memset(Resized, 0xBC, 40);
        AllocatorFacade::deallocate(Resized, 40, 8);
        AllocatorFacade::flushDeferredFrees();

        const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
        PICTOR_CHECK_EQ(Snap.GuardCorruptionCount, std::uint64_t{0});
        PICTOR_CHECK_EQ(Snap.UseAfterFreeCount, std::uint64_t{0});
        PICTOR_CHECK_EQ(Snap.CurrentBytes, std::size_t{0});
    }

    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

PICTOR_TEST_CASE(MemoryQuarantineDetectsUseAfterFreeWrite)
{
    // 验证 quarantine/UAF 检测路径确实生效(释放后写入 poison 区 → 事件).
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);

    void* Ptr = AllocatorFacade::allocate(64, 16);
    PICTOR_CHECK(Ptr != nullptr);
    if (Ptr)
    {
        std::memset(Ptr, 0xAA, 64);
        AllocatorFacade::deallocate(Ptr, 64, 16); // 进入 quarantine(poison 0xDD)

        std::memset(Ptr, 0xBB, 64); // 模拟 UAF 写入
        AllocatorFacade::flushDeferredFrees(); // 排空 quarantine → 扫描 → UAF 事件

        const MemoryStatisticsSnapshot Snap = Stats.getSnapshot();
        PICTOR_CHECK_EQ(Snap.UseAfterFreeCount, std::uint64_t{1});
    }

    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}
#endif
