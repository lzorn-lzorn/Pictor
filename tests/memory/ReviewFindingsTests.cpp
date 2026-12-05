// ReviewFindingsTests.cpp — 本次 code review 发现并修复的缺陷的回归测试。
//
// 覆盖(对应 review 报告中的编号):
//   * B1  MetadataBudget::acquireChunk 记账不对称(非页对齐请求多扣少记)
//   * H1  EncodedPtr 空句柄解码为非空野指针
//   * M3  MemoryLeakDetectorObserver::getLeakSnapshot 自观测(幽灵泄漏)
//   * M4  EncodedPtrFactory::make 构造抛异常时泄漏
//   * M5  EncodedPtr::allocateArray 尺寸回绕防护
//
// 这些用例修复前会失败/崩溃, 修复后全部通过; 同时作为防止回归的护栏.

#include "TestFramework.h"

#include <infra/memory/EncodedPtr.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/memory/detail/MetadataBudget.hpp>
#include <infra/memory/detail/VirtualMemory.hpp>

#include <limits>
#include <sstream>

using namespace pictor::infra;
using impl::EMetadataCategory;
using impl::MetadataBudget;

namespace
{
    // 构造即抛异常(抛 int, 不经过任何可能分配内存的异常对象).
    struct ThrowingCtor
    {
        ThrowingCtor() { throw 42; }
    };
} // namespace

// ---------------------------------------------------------------------------
// B1: acquireChunk 的记账口径必须与返回句柄的 ReservedSize 一致.
// 修复前: 非页对齐请求 acquire 记 raw Bytes, release 记页对齐后的 ReservedSize,
//         释放"多扣少记", 下溢钳制到 0 后抹掉其他存活元数据的记账.
// ---------------------------------------------------------------------------
PICTOR_TEST_CASE(MetadataBudgetAcquireChunkAccountingSymmetry)
{
    MetadataBudget& Budget = MetadataBudget::self();
    const size_t    Baseline     = Budget.getUsed(EMetadataCategory::ReportScratch);
    const size_t    BulkBaseline = Budget.getBulkChunkCount(EMetadataCategory::ReportScratch);
    const size_t    PageSize     = impl::VirtualMemory::getSystemPageSize();

    const impl::MetadataChunk Chunk = Budget.acquireChunk(
        EMetadataCategory::ReportScratch, /*Bytes=*/100, /*Align=*/16);
    PICTOR_CHECK(Chunk.isValid());
    if (!Chunk.isValid())
    {
        return;
    }

    // 记账应为页对齐后的实际预留字节(而非原始请求字节).
    PICTOR_CHECK_EQ(Budget.getUsed(EMetadataCategory::ReportScratch), Baseline + PageSize);
    PICTOR_CHECK_EQ(Budget.getBulkChunkCount(EMetadataCategory::ReportScratch), BulkBaseline + 1);
    // 返回句柄承载的是页对齐后的 ReservedSize(供 releaseChunk 归还系统).
    PICTOR_CHECK_EQ(Chunk.Bytes, PageSize);

    Budget.releaseChunk(EMetadataCategory::ReportScratch, Chunk);
    PICTOR_CHECK_EQ(Budget.getUsed(EMetadataCategory::ReportScratch), Baseline);
    PICTOR_CHECK_EQ(Budget.getBulkChunkCount(EMetadataCategory::ReportScratch), BulkBaseline);
}

// ---------------------------------------------------------------------------
// H1: 空句柄(Encoded==0)必须解码为 nullptr, 与 operator bool() 一致.
// 修复前: decode = Encoded ^ Salt, 盐非零, 空句柄解码成非空野指针,
//         releaseEncoded 会对野地址循环析构 → 崩溃/UB.
// ---------------------------------------------------------------------------
PICTOR_TEST_CASE(EncodedPtrEmptyHandleDecodesNull)
{
    EncodedPtr<std::int32_t> Empty;
    PICTOR_CHECK(!Empty);
    PICTOR_CHECK(Empty.get() == nullptr);
    PICTOR_CHECK(Empty.operator->() == nullptr);

    // release 空句柄必须是安全 no-op.
    PICTOR_CHECK_NO_THROW(Empty.release());
    PICTOR_CHECK(!Empty);
}

// ---------------------------------------------------------------------------
// M4: makeEncoded 在构造函数抛异常时必须归还已分配内存(不泄漏).
// 修复前: placement new 抛异常后 Raw 永不归还.
// ---------------------------------------------------------------------------
PICTOR_TEST_CASE(EncodedPtrMakeLeakOnConstructorThrow)
{
    MemoryStatisticsObserver Stats;
    AllocatorFacade::bindMemoryStatisticsObserver(Stats);
    const MemoryStatisticsSnapshot Before = Stats.getSnapshot();

    bool Threw = false;
    try
    {
        auto Ptr = makeEncoded<ThrowingCtor>();
        (void)Ptr;
    }
    catch (int)
    {
        Threw = true;
    }

    const MemoryStatisticsSnapshot After = Stats.getSnapshot();
    PICTOR_CHECK(Threw);
    // 分配与释放严格成对: 抛异常路径不残留字节, 也不残留未配对事件.
    PICTOR_CHECK_EQ(After.CurrentBytes, Before.CurrentBytes);
    PICTOR_CHECK_EQ(After.AllocateCount - Before.AllocateCount,
                    After.DeallocateCount - Before.DeallocateCount);
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Stats));
}

// ---------------------------------------------------------------------------
// M5: allocateArray 的尺寸乘法回绕防护.
// 修复前: Count*sizeof(T) 回绕成小值 → 少分配 + releaseArray 越界析构.
// ---------------------------------------------------------------------------
PICTOR_TEST_CASE(EncodedPtrAllocateArrayOverflowRejected)
{
    const size_t Huge = std::numeric_limits<size_t>::max() / sizeof(std::int32_t) + 2;
    bool         Threw = false;
    try
    {
        auto Arr = allocateEncoded<std::int32_t>(Huge);
        (void)Arr;
    }
    catch (const std::bad_alloc&)
    {
        Threw = true;
    }
    PICTOR_CHECK(Threw);
}

// ---------------------------------------------------------------------------
// M3: 泄漏报告快照自身不得被观测为"存活分配"(幽灵泄漏).
// 修复前: getLeakSnapshot 的 vector 经被替换的全局 new 分配 → 广播 Allocate
//         → 泄漏检测器把快照缓冲记录为存活分配.
// ---------------------------------------------------------------------------
PICTOR_TEST_CASE(LeakDetectorSnapshotNoSelfObservation)
{
    MemoryLeakDetectorObserver Leaks;
    AllocatorFacade::bindLeakDetectorObserver(Leaks);

    void* A = AllocatorFacade::allocate(256, 16);
    void* B = AllocatorFacade::allocate(512, 16);
    PICTOR_CHECK(A != nullptr && B != nullptr);
    PICTOR_CHECK_EQ(Leaks.getLeakCount(), std::size_t{2});

    // M3: getLeakSnapshot 的快照 vector 自身经被替换的全局 new 分配时,
    //     不得被本观测器记录为"存活分配"(幽灵泄漏).
    const auto Snapshot = Leaks.getLeakSnapshot();
    PICTOR_CHECK_EQ(Snapshot.size(), std::size_t{2});     // 只有 2 个真实泄漏
    PICTOR_CHECK_EQ(Leaks.getLeakCount(), std::size_t{2}); // 计数不被快照污染

    // reportLeaks 同样不得引入幽灵泄漏(其向输出流写入时的缓冲分配被抑制).
    std::ostringstream Out;
    PICTOR_CHECK(Leaks.reportLeaks(Out));
    PICTOR_CHECK_EQ(Leaks.getLeakCount(), std::size_t{2});

    AllocatorFacade::deallocate(A, 256, 16);
    AllocatorFacade::deallocate(B, 512, 16);
    PICTOR_CHECK(Leaks.isEmpty());
    PICTOR_CHECK(AllocatorFacade::unbindObserver(Leaks));
}
