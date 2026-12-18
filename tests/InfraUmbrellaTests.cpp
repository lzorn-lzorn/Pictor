// InfraUmbrellaTests.cpp — Infra.hpp 统一入口头冒烟测试.
//
// 验证两点:
//   ① 仅包含 <infra/Infra.hpp> 即可使用 infra 各模块的公共能力(编译期);
//   ② 公共基础定义(Common.hpp)自洽: 对齐工具 / 大小常量 / 分支宏.

#include "TestFramework.h"

#include <infra/Infra.hpp>

#include <cstdint>

namespace {

// 仅引用符号, 验证统一入口头真的带出了各模块
struct UmbrellaSmoke {
    void touch() const noexcept {
        (void)infra::isPowerOfTwo(4);
        (void)infra::alignup(size_t{5}, size_t{8});
        (void)infra::CacheLineSize;
        (void)infra::getMonotonicMicroseconds();
        (void)infra::InvalidWindow;
        (void)infra::PlatformEvent{};
        (void)infra::FontMatchRequest{};
    }
};

} // namespace

PICTOR_TEST_CASE(InfraUmbrellaCommonDefinitions) {
    // 对齐工具
    PICTOR_CHECK(infra::isPowerOfTwo(64));
    PICTOR_CHECK(!infra::isPowerOfTwo(63));
    PICTOR_CHECK(!infra::isPowerOfTwo(0));
    PICTOR_CHECK_EQ(infra::alignup(size_t{5}, size_t{8}), size_t{8});
    PICTOR_CHECK_EQ(infra::alignup(size_t{8}, size_t{8}), size_t{8});
    PICTOR_CHECK_EQ(infra::aligndown(size_t{13}, size_t{8}), size_t{8});
    PICTOR_CHECK_EQ(infra::roundUpToPowerOfTwo(size_t{1}), size_t{1});
    PICTOR_CHECK_EQ(infra::roundUpToPowerOfTwo(size_t{2}), size_t{2});
    PICTOR_CHECK_EQ(infra::roundUpToPowerOfTwo(size_t{3}), size_t{4});
    PICTOR_CHECK_EQ(infra::roundUpToPowerOfTwo(size_t{65}), size_t{128});

    // 大小单位与缓存行
    PICTOR_CHECK_EQ(infra::Kibibyte, size_t{1024});
    PICTOR_CHECK_EQ(infra::Mebibyte, size_t{1024 * 1024});
    PICTOR_CHECK_EQ(infra::Gibibyte, size_t{1024ull * 1024 * 1024});
    PICTOR_CHECK(infra::CacheLineSize >= 64);

    // 分支提示宏可编译且保持正常布尔语义(__builtin_expect 返回表达式值)
    PICTOR_CHECK(LIKELY(true));
    PICTOR_CHECK(!LIKELY(false));
    PICTOR_CHECK(UNLIKELY(true));
    PICTOR_CHECK(!UNLIKELY(false));
}

PICTOR_TEST_CASE(InfraUmbrellaCrossModuleSymbols) {
    UmbrellaSmoke Smoke;
    Smoke.touch();

    // 平台事件词汇与字体词汇经统一入口可用
    infra::PlatformEvent Event;
    Event.Type = infra::EEventType::FontDatabaseChanged;
    PICTOR_CHECK_EQ(Event.Type, infra::EEventType::FontDatabaseChanged);

    infra::FontMatchRequest Request;
    Request.FamilyName = "Smoke";
    PICTOR_CHECK_EQ(Request.FamilyName, std::string{"Smoke"});

    // 时间原语经统一入口可用
    uint64_t const First = infra::getMonotonicMicroseconds();
    uint64_t const Second = infra::getMonotonicMicroseconds();
    PICTOR_CHECK(Second >= First);
}
