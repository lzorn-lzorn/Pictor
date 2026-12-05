//
// SecurityHardeningTests.cpp — H2 内存安全加固测试:
//   随机盐 canary / 内部指针编码(FreeList) / 页级 guard page / 堆一致性校验 /
//   托管编码指针(EncodedPtr).
//
#include "TestFramework.h"

#include <infra/memory/EncodedPtr.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/memory/detail/FreeList.hpp>
#include <infra/memory/detail/MemoryCommon.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if !defined(_WIN32)
#   include <sys/wait.h>
#   include <unistd.h>
#endif

using namespace pictor::infra;

namespace {
constexpr size_t GuardBytesLocal = 16;

// 镜像引擎内部 SmallGuardOffset: 守卫构建下用户指针相对块首的偏移.
constexpr size_t SmallGuardOffsetLocal =
    (sizeof(DebugHeader) + GuardBytesLocal + impl::SmallBlockAlignment - 1) &
    ~(impl::SmallBlockAlignment - 1);

/** @brief 块首地址 = 用户指针 - 守卫偏移(Release 无守卫时为 0). */
size_t blockStartOffset() noexcept {
    if constexpr (MemoryCompileEnableDebugGuards) {
        return SmallGuardOffsetLocal;
    }
    return 0;
}
} // namespace

PICTOR_TEST_CASE(MemorySecurityRandomCanaryDistinctPerAllocation)
{
    if constexpr (MemoryCompileEnableDebugGuards && MemoryCompileEnableRandomCanary) {
        void *A = AllocatorFacade::allocate(64);
        void *B = AllocatorFacade::allocate(64);
        PICTOR_CHECK(A != nullptr);
        PICTOR_CHECK(B != nullptr);

        const auto *HeaderA = reinterpret_cast<const DebugHeader *>(
            static_cast<const std::byte *>(A) - blockStartOffset());
        const auto *HeaderB = reinterpret_cast<const DebugHeader *>(
            static_cast<const std::byte *>(B) - blockStartOffset());

        // 每个分配的 canary 根值互不相同且非零(盐 + AllocationId 派生).
        PICTOR_CHECK_NE(HeaderA->Canary, HeaderB->Canary);
        PICTOR_CHECK_NE(HeaderA->Canary, std::uint64_t{0});
        PICTOR_CHECK_NE(HeaderB->Canary, std::uint64_t{0});

        // 前守卫字节随分配不同(不再是对手可预测的固定常量).
        const auto *FrontA = static_cast<const std::uint8_t *>(A) - GuardBytesLocal;
        const auto *FrontB = static_cast<const std::uint8_t *>(B) - GuardBytesLocal;
        PICTOR_CHECK(std::memcmp(FrontA, FrontB, GuardBytesLocal) != 0);

        AllocatorFacade::deallocate(B, 64);
        AllocatorFacade::deallocate(A, 64);
        AllocatorFacade::flushDeferredFrees();
    }
}

PICTOR_TEST_CASE(MemorySecurityFreeListEncodingRoundTrip)
{
    if constexpr (MemoryCompileEnablePointerEncoding) {
        // 编码开启时 push/pop 语义与明文一致.
        std::vector<void *> Nodes(64);
        impl::FreeList       List;
        for (auto &Node : Nodes) {
            List.push(&Node);
        }
        PICTOR_CHECK_EQ(List.getCount(), size_t{64});

        void *Tail = nullptr;
        void *Head = List.popBatch(63, Tail);
        PICTOR_CHECK(Head != nullptr);
        List.pushBatch(Head, Tail, 63);
        for (auto It = Nodes.rbegin(); It != Nodes.rend(); ++It) {
            PICTOR_CHECK(List.pop() == &*It);
        }

        // 混淆形态: 块首存储的是编码后的 next, 而非明文指针; 解码可还原.
        void *Slot = nullptr;
        List.push(&Slot);
        const void *Stored = *reinterpret_cast<void *const *>(&Slot);
        PICTOR_CHECK(impl::obfuscateBlockLink(&Slot, Stored) == nullptr);
        PICTOR_CHECK(List.pop() == &Slot);
    }
}

PICTOR_TEST_CASE(MemoryHeapIntegrityHealthyAfterChurn)
{
    // 小对象 + 大对象 churn 后堆结构必须自洽.
    for (int Round = 0; Round < 4; ++Round) {
        for (const size_t Size : {16u, 64u, 512u, 4096u, 65536u}) {
            for (int I = 0; I < 16; ++I) {
                void *Ptr = AllocatorFacade::allocate(Size);
                PICTOR_CHECK(Ptr != nullptr);
                AllocatorFacade::deallocate(Ptr, Size);
            }
        }
        void *Big = AllocatorFacade::allocate(300u * 1024u);
        PICTOR_CHECK(Big != nullptr);
        AllocatorFacade::deallocate(Big, 300u * 1024u);
        AllocatorFacade::flushDeferredFrees();
    }

    // 保留若干活块: Full 模式会逐块校验其内容(header/守卫).
    std::vector<void *> Live;
    Live.push_back(AllocatorFacade::allocate(32));
    Live.push_back(AllocatorFacade::allocate(1024));
    Live.push_back(AllocatorFacade::allocate(300u * 1024u));

    const HeapIntegrityReport Report = AllocatorFacade::checkHeapIntegrity(HeapCheckMode::Full);
    if (!Report.Healthy) {
        for (size_t I = 0; I < Report.IssueCount; ++I) {
            std::printf("[heapcheck] kind=%d addr=%p size=%zu msg=%s\n",
                        static_cast<int>(Report.Issues[I].Kind),
                        reinterpret_cast<void *>(Report.Issues[I].Address),
                        Report.Issues[I].Size,
                        Report.Issues[I].Message);
        }
    }
    PICTOR_CHECK(Report.Healthy);

    for (void *Ptr : Live) {
        AllocatorFacade::deallocateUnknown(Ptr);
    }
    AllocatorFacade::flushDeferredFrees();
}

PICTOR_TEST_CASE(MemoryHeapIntegrityDetectsCorruptedFreelistLink)
{
    constexpr size_t Size = 64;
    void *           A    = AllocatorFacade::allocate(Size);
    void *           B    = AllocatorFacade::allocate(Size);
    PICTOR_CHECK(A != nullptr);
    PICTOR_CHECK(B != nullptr);

    AllocatorFacade::deallocate(A, Size);
    AllocatorFacade::deallocate(B, Size);
    AllocatorFacade::flushDeferredFrees(); // 落地到中央池 span freelist

    // 破坏空闲块 A 首 8 字节(内嵌 next 指针)为堆外地址(先保存原文以便恢复).
    auto *      Link      = reinterpret_cast<void **>(static_cast<std::byte *>(A) - blockStartOffset());
    const void *SavedLink = *Link;
    *Link                 = reinterpret_cast<void *>(static_cast<uintptr_t>(0x0000DEADDEAD0000ull));

    const HeapIntegrityReport Report = AllocatorFacade::checkHeapIntegrity(HeapCheckMode::Full);
    PICTOR_CHECK(!Report.Healthy);
    PICTOR_CHECK(Report.IssueCount > 0);

    bool FoundStructureIssue = false;
    for (size_t I = 0; I < Report.IssueCount; ++I) {
        if (Report.Issues[I].Kind == EHeapIssueKind::Structure) {
            FoundStructureIssue = true;
        }
    }
    PICTOR_CHECK(FoundStructureIssue);

    // 恢复原链并确认堆重新自洽(避免污染后续测试).
    *Link                         = const_cast<void *>(SavedLink);
    const HeapIntegrityReport Ok = AllocatorFacade::checkHeapIntegrity(HeapCheckMode::Structure);
    PICTOR_CHECK(Ok.Healthy);
    AllocatorFacade::flushDeferredFrees();
}

PICTOR_TEST_CASE(MemoryHeapIntegrityDetectsDedicatedGuardCorruption)
{
    if constexpr (MemoryCompileEnableDebugGuards) {
        constexpr size_t Size = 300u * 1024u;
        auto *Ptr = static_cast<std::uint8_t *>(AllocatorFacade::allocate(Size));
        PICTOR_CHECK(Ptr != nullptr);

        // 保存后置守卫原文 → 破坏 → Full 校验应报 Guard 类问题 → 恢复原文释放.
        std::uint8_t Saved[GuardBytesLocal];
        std::memcpy(Saved, Ptr + Size, GuardBytesLocal);
        std::memset(Ptr + Size, 0x42, GuardBytesLocal);

        const HeapIntegrityReport Report = AllocatorFacade::checkHeapIntegrity(HeapCheckMode::Full);
        PICTOR_CHECK(!Report.Healthy);

        bool FoundGuardIssue = false;
        for (size_t I = 0; I < Report.IssueCount; ++I) {
            if (Report.Issues[I].Kind == EHeapIssueKind::Guard) {
                FoundGuardIssue = true;
            }
        }
        PICTOR_CHECK(FoundGuardIssue);

        std::memcpy(Ptr + Size, Saved, GuardBytesLocal);
        AllocatorFacade::deallocate(Ptr, Size);
        AllocatorFacade::flushDeferredFrees();
    }
}

PICTOR_TEST_CASE(MemoryGuardPageFaultsOnOverflow)
{
    if constexpr (MemoryCompileEnableGuardPages) {
#if !defined(_WIN32)
        constexpr size_t Size = 1024;
        auto *Ptr = static_cast<std::uint8_t *>(AllocatorFacade::allocateGuarded(Size));
        PICTOR_CHECK(Ptr != nullptr);

        const size_t PageSize = AllocatorFacade::getSystemPageSize();
        Ptr[0] = 1; // 页内写入正常

        // 越界访问点: 用户区末尾再往后至少两整页 → 必落在 PROT_NONE guard page.
        const uintptr_t UserEnd = reinterpret_cast<uintptr_t>(Ptr) + Size;
        const uintptr_t FaultAt = (UserEnd + 2 * PageSize) & ~(PageSize - 1);

        const pid_t Child = fork();
        if (Child == 0) {
            *reinterpret_cast<volatile std::uint8_t *>(FaultAt) = 1; // 应 SIGSEGV/SIGBUS
            _exit(0);
        }
        int Status = 0;
        waitpid(Child, &Status, 0);
        const bool Faulted = WIFSIGNALED(Status) &&
                             (WTERMSIG(Status) == SIGSEGV || WTERMSIG(Status) == SIGBUS);
        PICTOR_CHECK(Faulted);

        AllocatorFacade::deallocate(Ptr, Size);
        AllocatorFacade::flushDeferredFrees();
#else
        PICTOR_CHECK(true);
#endif
    }
}

PICTOR_TEST_CASE(MemoryEncodedPtrRoundTrip)
{
    auto P = makeEncoded<std::int32_t>(42);
    PICTOR_CHECK(P);
    PICTOR_CHECK_EQ(*P, 42);
    *P = 100;
    PICTOR_CHECK_EQ(*P, 100);
    PICTOR_CHECK(P.get() != nullptr);
    releaseEncoded(P); // 析构 + 释放
    PICTOR_CHECK(!P);

    auto Arr = allocateEncoded<std::int32_t>(16);
    PICTOR_CHECK(Arr);
    for (std::int32_t I = 0; I < 16; ++I) {
        Arr.get()[I] = I;
    }
    PICTOR_CHECK_EQ(Arr.get()[15], 15);
    releaseEncoded(Arr, 16);
    PICTOR_CHECK(!Arr);

    AllocatorFacade::flushDeferredFrees();
}
