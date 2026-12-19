// TestFramework.hpp — CaelumTests 轻量测试框架(零第三方依赖).
//
// 用法:
//   CAELUM_TEST(TestName) { CAELUM_CHECK(...); CAELUM_CHECK_EQ(...); }
// 断言失败记录文件/行/表达式并终止当前用例; RunAllTests 返回失败数.

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::test {

struct TestCase
{
    char const* Name{nullptr};
    void (*Fn)(){nullptr};
};

std::vector<TestCase>& Registry();

struct Registrar
{
    Registrar(char const* Name, void (*Fn)());
};

namespace detail {
struct TestAbort
{
};
void ReportFailure(char const* File, int Line, char const* Expr);
[[noreturn]] void FailNow();
int& FailureCount();
} // namespace detail

// ---- 分配跟踪(TestMain.cpp 定义全局 new/delete 覆写) ----
inline thread_local bool g_trackAllocations = false;
inline thread_local std::int64_t g_allocationCount = 0;
inline thread_local std::int64_t g_allocationBytes = 0;

struct AllocationGuard
{
    explicit AllocationGuard()
    {
        Previous_ = g_trackAllocations;
        g_trackAllocations = true;
        g_allocationCount = 0;
        g_allocationBytes = 0;
    }
    ~AllocationGuard()
    {
        g_trackAllocations = Previous_;
    }
    [[nodiscard]] std::int64_t Count() const noexcept { return g_allocationCount; }
    [[nodiscard]] std::int64_t Bytes() const noexcept { return g_allocationBytes; }

private:
    bool Previous_;
};

// ---- 断言宏(变参以容纳花括号初始化列表中的逗号) ----
#define CAELUM_CHECK(...)                                                            \
    do                                                                               \
    {                                                                                \
        if (!(__VA_ARGS__))                                                          \
        {                                                                            \
            ::caelum::test::detail::ReportFailure(__FILE__, __LINE__, #__VA_ARGS__); \
            ::caelum::test::detail::FailNow();                                       \
        }                                                                            \
    } while (0)

#define CAELUM_CHECK_EQ(Lhs, Rhs)                                                            \
    do                                                                                      \
    {                                                                                       \
        if (!((Lhs) == (Rhs)))                                                              \
        {                                                                                   \
            ::caelum::test::detail::ReportFailure(__FILE__, __LINE__, #Lhs " == " #Rhs);    \
            ::caelum::test::detail::FailNow();                                              \
        }                                                                                   \
    } while (0)

#define CAELUM_CHECK_TRUE(Cond) CAELUM_CHECK(Cond)
#define CAELUM_CHECK_FALSE(Cond) CAELUM_CHECK(!(Cond))

int RunAllTests();

} // namespace caelum::test

#define CAELUM_TEST(Name)                                                        \
    static void Name();                                                          \
    static ::caelum::test::Registrar Register_##Name(#Name, &Name);              \
    static void Name()
