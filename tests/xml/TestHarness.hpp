#pragma once
// ============================================================================
// TestHarness.hpp — 自包含测试骨架(无第三方框架)
// ============================================================================
//
// 用法:
//   TEST_CASE(名字) { CHECK(条件); CHECK_EQ(左, 右); REQUIRE(条件); }
// 失败抛 TestFailure(带文件:行号); main 逐个运行并汇总。注册经函数局部
// 静态 vector, 无静态初始化顺序问题。

#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace testkit {

struct TestCase {
    std::string_view Name;
    void (*Run)();
};

inline std::vector<TestCase>& getRegistry()
{
    static std::vector<TestCase> Registry;
    return Registry;
}

struct TestFailure final : std::exception {
    explicit TestFailure(std::string Message) : MessageValue(std::move(Message)) {}
    [[nodiscard]] char const* what() const noexcept override { return MessageValue.c_str(); }
    std::string MessageValue;
};

struct TestRegistrar {
    TestRegistrar(std::string_view Name, void (*Run)()) { getRegistry().push_back({Name, Run}); }
};

inline int runAllTests()
{
    size_t Failed = 0;
    for (TestCase const& Test : getRegistry()) {
        try {
            Test.Run();
            std::printf("[PASS] %s\n", Test.Name.data());
        } catch (TestFailure const& Failure) {
            ++Failed;
            std::printf("[FAIL] %s\n       %s\n", Test.Name.data(), Failure.what());
        } catch (std::exception const& E) {
            ++Failed;
            std::printf("[FAIL] %s\n       unexpected exception: %s\n", Test.Name.data(), E.what());
        } catch (...) {
            ++Failed;
            std::printf("[FAIL] %s\n       unknown exception\n", Test.Name.data());
        }
    }
    std::printf("%zu tests, %zu failed\n", getRegistry().size(), Failed);
    return Failed == 0 ? 0 : 1;
}

} // namespace testkit

#define TEST_CASE(Name)                                                        \
    static void Name##TestBody();                                              \
    static ::testkit::TestRegistrar const Name##TestRegistrar(#Name,           \
                                                              &Name##TestBody);\
    static void Name##TestBody()

#define CHECK(Condition)                                                       \
    do {                                                                       \
        if (!(Condition)) {                                                    \
            throw ::testkit::TestFailure(std::string("CHECK failed: ")         \
                + #Condition + " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")"); \
        }                                                                      \
    } while (false)

#define CHECK_EQ(Left, Right)                                                  \
    do {                                                                       \
        auto const& CheckLeftValue = (Left);                                   \
        auto const& CheckRightValue = (Right);                                 \
        if (!(CheckLeftValue == CheckRightValue)) {                            \
            throw ::testkit::TestFailure(std::string("CHECK_EQ failed: ")      \
                + #Left + " == " + #Right + " (" + __FILE__ + ":"              \
                + std::to_string(__LINE__) + ")");                             \
        }                                                                      \
    } while (false)

#define REQUIRE(Condition)                                                     \
    do {                                                                       \
        if (!(Condition)) {                                                    \
            throw ::testkit::TestFailure(std::string("REQUIRE failed: ")       \
                + #Condition + " (" + __FILE__ + ":" + std::to_string(__LINE__) + ")"); \
        }                                                                      \
    } while (false)
