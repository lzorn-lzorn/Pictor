// NullFontProvider.cpp — 无字体能力平台的占位提供者.
//
// 供尚未实现原生字体后端(Linux fontconfig 等)的平台使用: 全部能力为
// false, 枚举为空、匹配为空结果 —— 引擎据此降级为"仅随包字体".
// 同时是 IFontProvider 的最小参考实现.
// (Apple=CoreTextFontProvider, Windows=WindowsFontProvider, 各自平台实现.)

#include <infra/platform/font/IFontProvider.hpp>

#if !defined(__APPLE__) && !defined(_WIN32)
// Apple 平台由 CoreTextFontProvider.cpp、Windows 由
// WindowsFontProvider.cpp 提供实现, 本占位仅服务其余平台.

namespace infra::platform {

namespace {

class NullFontProvider final : public IFontProvider {
public:
    [[nodiscard]] FontProviderCapabilities capabilities() const noexcept override {
        return {};
    }

    [[nodiscard]] std::vector<FontDescriptor> enumerateFonts() override {
        return {};
    }

    [[nodiscard]] FontMatchResult matchFont(FontMatchRequest const& Request) override {
        (void)Request;
        return {};
    }

    [[nodiscard]] std::vector<FontMatchResult> fallbackChain(std::string_view Language) override {
        (void)Language;
        return {};
    }

    [[nodiscard]] uint64_t revision() const noexcept override {
        return 0;
    }
};

} // namespace

std::unique_ptr<IFontProvider> createNativeFontProvider() {
    return std::make_unique<NullFontProvider>();
}

} // namespace infra::platform

#endif // !defined(__APPLE__) && !defined(_WIN32)
