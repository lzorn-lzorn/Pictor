// TestMain.cpp — CaelumTests 入口 + 全局分配计数(零分配断言执法, §15.1).
//
// 全局 new/delete 覆写仅在 AllocationGuard 作用域内计数(线程本地开关),
// 供 ZeroAllocMove 等测试断言"稳态零分配"。

#include "TestFramework.hpp"

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <new>

// ============================ 分配覆写(计数) =================================
//
// 实现约束: 返回指针必须是分配块基址、且不得占用 P[-1] 存储元数据 ——
// MSVC STL 的向量分配路径(_Allocate_manually_vector_aligned)会自行使用
// 返回指针前的字存偏移, 覆写若在此写入会造成 Release 堆损坏。
// 对齐路径: Windows 经 _aligned_malloc/_aligned_free(基址即返回指针, 语义与
// CRT 默认一致), POSIX(macOS/Linux)经 posix_memalign/free;
// 普通路径经 malloc/free。

#if defined(_WIN32)
#    include <malloc.h>   // _aligned_malloc / _aligned_free
#else
#    include <cstdlib>    // posix_memalign / free
#endif
#include <new>

namespace {

void* TrackedAllocate(std::size_t Size)
{
    if (caelum::test::g_trackAllocations)
    {
        ++caelum::test::g_allocationCount;
        caelum::test::g_allocationBytes += static_cast<std::int64_t>(Size);
    }
    void* P = std::malloc(Size ? Size : 1);
    if (!P)
    {
        throw std::bad_alloc();
    }
    return P;
}

void* TrackedAlignedAllocate(std::size_t Size, std::size_t Alignment)
{
    if (caelum::test::g_trackAllocations)
    {
        ++caelum::test::g_allocationCount;
        caelum::test::g_allocationBytes += static_cast<std::int64_t>(Size);
    }
    const std::size_t Align = Alignment > alignof(std::max_align_t)
                                  ? Alignment
                                  : static_cast<std::size_t>(alignof(std::max_align_t));
#if defined(_WIN32)
    void* P = _aligned_malloc(Size ? Size : 1, Align);
#else
    void* P = nullptr;
    if (posix_memalign(&P, Align, Size ? Size : 1) != 0)
    {
        P = nullptr;
    }
#endif
    if (!P)
    {
        throw std::bad_alloc();
    }
    return P;
}

void TrackedAlignedFree(void* P) noexcept
{
#if defined(_WIN32)
    TrackedAlignedFree(P);
#else
    std::free(P);
#endif
}

} // namespace

void* operator new(std::size_t Size)
{
    return TrackedAllocate(Size);
}

void* operator new[](std::size_t Size)
{
    return TrackedAllocate(Size);
}

void* operator new(std::size_t Size, std::align_val_t Alignment)
{
    return TrackedAlignedAllocate(Size, static_cast<std::size_t>(Alignment));
}

void* operator new[](std::size_t Size, std::align_val_t Alignment)
{
    return TrackedAlignedAllocate(Size, static_cast<std::size_t>(Alignment));
}

void operator delete(void* P) noexcept
{
    std::free(P);
}

void operator delete[](void* P) noexcept
{
    std::free(P);
}

void operator delete(void* P, std::size_t) noexcept
{
    std::free(P);
}

void operator delete[](void* P, std::size_t) noexcept
{
    std::free(P);
}

void operator delete(void* P, std::align_val_t) noexcept
{
    TrackedAlignedFree(P);
}

void operator delete[](void* P, std::align_val_t) noexcept
{
    TrackedAlignedFree(P);
}

void operator delete(void* P, std::size_t, std::align_val_t) noexcept
{
    TrackedAlignedFree(P);
}

void operator delete[](void* P, std::size_t, std::align_val_t) noexcept
{
    TrackedAlignedFree(P);
}

// ============================ 框架实现 ========================================

namespace caelum::test {

std::vector<TestCase>& Registry()
{
    static std::vector<TestCase> R;
    return R;
}

Registrar::Registrar(char const* Name, void (*Fn)())
{
    Registry().push_back({Name, Fn});
}

namespace detail {

int& FailureCount()
{
    static int Count = 0;
    return Count;
}

void ReportFailure(char const* File, int Line, char const* Expr)
{
    ++FailureCount();
    std::printf("    [FAIL] %s:%d: %s\n", File, Line, Expr);
}

[[noreturn]] void FailNow()
{
    throw TestAbort{};   // 用异常终止当前用例(用例包裹 try-catch)
}

} // namespace detail

int RunAllTests()
{
    std::printf("=== CaelumTests: %zu test case(s) ===\n", Registry().size());
    std::size_t Passed = 0;
    int Failures = 0;
    for (TestCase const& Test : Registry())
    {
        const int Before = detail::FailureCount();
        std::printf("[ RUN ] %s\n", Test.Name);
        try
        {
            Test.Fn();
        }
        catch (detail::TestAbort const&)
        {
            // 断言失败已记录.
        }
        catch (std::exception const& E)
        {
            std::printf("    [FAIL] unexpected exception: %s\n", E.what());
            ++detail::FailureCount();
        }
        catch (...)
        {
            std::printf("    [FAIL] unknown exception\n");
            ++detail::FailureCount();
        }
        if (detail::FailureCount() == Before)
        {
            ++Passed;
            std::printf("[  OK ] %s\n", Test.Name);
        }
        else
        {
            Failures += detail::FailureCount() - Before;
        }
    }
    std::printf("=== %zu passed, %d assertion failure(s) ===\n", Passed, Failures);
    return Failures == 0 ? 0 : 1;
}

} // namespace caelum::test

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 无缓冲: 崩溃前输出不丢失
    std::printf("CaelumTests — engine-independent UI framework tests\n");
    return caelum::test::RunAllTests();
}
