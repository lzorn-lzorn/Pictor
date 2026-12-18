// PlatformFontTests.cpp — 系统字体子模块单元测试(Mock/Null 后端 + CoreText
// 提供者, 无 SDL).
//
// 覆盖: 能力标志 / 枚举 / 匹配(精确家族 + 最近字重 + 斜体优先)/ 回退链 /
//       FontDatabaseChanged 对账事件(基线不产生事件)/ 未初始化错误路径 /
//       CoreText 提供者的真实系统行为(仅 Apple).

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/MockBackend.hpp>
#include <infra/platform/backends/NullBackend.hpp>
#include <infra/platform/font/IFontProvider.hpp>

#include <string>
#include <vector>

namespace {

[[nodiscard]] bool initMockApp(infra::GenericApplication &App,
                               infra::platform::MockBackend *&OutMock) {
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createMockBackend();
    if (!App.initialize(std::move(Desc))) {
        return false;
    }
    OutMock = static_cast<infra::platform::MockBackend *>(App.getBackend());
    return OutMock != nullptr;
}

/// @brief 构造测试字体集: Alpha 400/700, Beta 700 斜体.
[[nodiscard]] std::vector<infra::FontDescriptor> makeTestFonts() {
    std::vector<infra::FontDescriptor> Fonts;
    infra::FontDescriptor AlphaRegular;
    AlphaRegular.FamilyName = "Alpha Sans";
    AlphaRegular.StyleName  = "Regular";
    AlphaRegular.Weight     = 400;
    AlphaRegular.SourcePath = "/fonts/alpha-regular.ttf";
    Fonts.push_back(AlphaRegular);

    infra::FontDescriptor AlphaBold;
    AlphaBold.FamilyName = "Alpha Sans";
    AlphaBold.StyleName  = "Bold";
    AlphaBold.Weight     = 700;
    AlphaBold.SourcePath = "/fonts/alpha-bold.ttf";
    Fonts.push_back(AlphaBold);

    infra::FontDescriptor BetaItalic;
    BetaItalic.FamilyName = "Beta Serif";
    BetaItalic.StyleName  = "Bold Italic";
    BetaItalic.Weight     = 700;
    BetaItalic.Italic     = true;
    BetaItalic.Monospace  = true;
    BetaItalic.SourcePath = "/fonts/beta-bolditalic.ttf";
    Fonts.push_back(BetaItalic);
    return Fonts;
}

} // namespace

PICTOR_TEST_CASE(PlatformFontMockCapabilitiesAndEnumeration) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initMockApp(App, Mock));
    auto &Fonts = App.getFontManager();

    PICTOR_CHECK(App.getCapabilities().FontEnumeration);
    PICTOR_CHECK(App.getCapabilities().FontMatching);
    PICTOR_CHECK(App.getCapabilities().FontFallbackChain);

    Mock->scriptSetFonts(makeTestFonts());
    std::vector<infra::FontDescriptor> const Enumerated = Fonts.enumerateSystemFonts();
    PICTOR_CHECK_EQ(Enumerated.size(), size_t{3});
    PICTOR_CHECK_EQ(Enumerated[0].FamilyName, std::string{"Alpha Sans"});
    PICTOR_CHECK_EQ(Enumerated[0].Weight, uint16_t{400});
    PICTOR_CHECK_EQ(Enumerated[1].Weight, uint16_t{700});
    PICTOR_CHECK(Enumerated[2].Italic);
    PICTOR_CHECK(Enumerated[2].Monospace);
    PICTOR_CHECK_EQ(Enumerated[1].SourcePath, std::string{"/fonts/alpha-bold.ttf"});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformFontMockMatching) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initMockApp(App, Mock));
    auto &Fonts = App.getFontManager();
    Mock->scriptSetFonts(makeTestFonts());

    // 精确家族 + 字重
    infra::FontMatchRequest Request;
    Request.FamilyName = "Alpha Sans";
    Request.Weight     = 700;
    infra::FontMatchResult const Bold = Fonts.matchFont(Request);
    PICTOR_CHECK_EQ(Bold.Font.FamilyName, std::string{"Alpha Sans"});
    PICTOR_CHECK_EQ(Bold.Font.Weight, uint16_t{700});
    PICTOR_CHECK(!Bold.IsFallback);

    // 最近字重: 请求 500 → 400(距离 100 < 200)
    Request.Weight = 500;
    PICTOR_CHECK_EQ(Fonts.matchFont(Request).Font.Weight, uint16_t{400});

    // 斜体优先: Beta 家族只有斜体条目
    Request.FamilyName = "Beta Serif";
    Request.Weight     = 700;
    Request.Italic     = true;
    infra::FontMatchResult const Italic = Fonts.matchFont(Request);
    PICTOR_CHECK(Italic.Font.Italic);
    PICTOR_CHECK_EQ(Italic.Font.SourcePath, std::string{"/fonts/beta-bolditalic.ttf"});

    // 未知家族 → 回退链首项
    infra::FontMatchResult FallbackEntry;
    FallbackEntry.Font.FamilyName = "Fallback Font";
    FallbackEntry.IsFallback      = true;
    Mock->scriptSetFontFallback({FallbackEntry});

    Request.FamilyName = "Not Installed";
    infra::FontMatchResult const Fallback = Fonts.matchFont(Request);
    PICTOR_CHECK_EQ(Fallback.Font.FamilyName, std::string{"Fallback Font"});
    PICTOR_CHECK(Fallback.IsFallback);

    // 回退链查询
    std::vector<infra::FontMatchResult> const Chain = Fonts.fallbackChain("zh-Hans");
    PICTOR_CHECK_EQ(Chain.size(), size_t{1});
    PICTOR_CHECK(Chain[0].IsFallback);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformFontDatabaseChangedEvent) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initMockApp(App, Mock));
    auto &Events = App.getEventSource();

    // 初始化已记录基线: 无变更时 pump 不产生字体事件
    Events.pump(infra::EPumpPolicy::Poll);
    size_t Count = 0;
    for (infra::PlatformEvent const &Event : Events.drain()) {
        (void)Event;
        ++Count;
    }
    PICTOR_CHECK_EQ(Count, size_t{1});  // 仅初始对账的 MonitorConnected

    // 字体库版本递增 → 对账发出 FontDatabaseChanged
    Mock->scriptBumpFontRevision();
    Events.pump(infra::EPumpPolicy::Poll);
    bool SawFontEvent = false;
    for (infra::PlatformEvent const &Event : Events.drain()) {
        if (Event.Type == infra::EEventType::FontDatabaseChanged) {
            SawFontEvent = true;
        }
    }
    PICTOR_CHECK(SawFontEvent);

    // 版本未变 → 不再产生
    Events.pump(infra::EPumpPolicy::Poll);
    for (infra::PlatformEvent const &Event : Events.drain()) {
        PICTOR_CHECK_NE(Event.Type, infra::EEventType::FontDatabaseChanged);
    }
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformFontNullBackend) {
    infra::GenericApplication App;
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createNullBackend();
    PICTOR_CHECK(App.initialize(std::move(Desc)));
    auto &Fonts = App.getFontManager();

    // 能力全 false → 引擎应降级为"仅随包字体"
    PICTOR_CHECK(!App.getCapabilities().FontEnumeration);
    PICTOR_CHECK(!App.getCapabilities().FontMatching);
    PICTOR_CHECK(!App.getCapabilities().FontFallbackChain);

    PICTOR_CHECK_EQ(Fonts.enumerateSystemFonts().size(), size_t{0});
    infra::FontMatchRequest Request;
    Request.FamilyName = "Anything";
    PICTOR_CHECK(Fonts.matchFont(Request).Font.FamilyName.empty());
    PICTOR_CHECK_EQ(Fonts.fallbackChain("zh-Hans").size(), size_t{0});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformFontNotInitialized) {
    infra::GenericApplication Uninitialized;
    auto &Fonts = Uninitialized.getFontManager();
    PICTOR_CHECK_EQ(Fonts.enumerateSystemFonts().size(), size_t{0});
    PICTOR_CHECK_EQ(Fonts.lastError().Code, infra::EStatus::NotInitialized);
    PICTOR_CHECK(Fonts.matchFont(infra::FontMatchRequest{}).Font.FamilyName.empty());
    PICTOR_CHECK_EQ(Fonts.lastError().Code, infra::EStatus::NotInitialized);
}

#if defined(__APPLE__)
PICTOR_TEST_CASE(PlatformFontCoreTextProvider) {
    // 真实系统字体库(CoreText, headless 可用)
    auto Provider = infra::platform::createNativeFontProvider();
    PICTOR_CHECK(Provider != nullptr);
    infra::platform::FontProviderCapabilities const Caps = Provider->capabilities();
    PICTOR_CHECK(Caps.Enumeration);
    PICTOR_CHECK(Caps.Matching);
    PICTOR_CHECK(Caps.FallbackChain);

    // 枚举: 系统字体非空, 且家族名/路径有效
    std::vector<infra::FontDescriptor> const Fonts = Provider->enumerateFonts();
    PICTOR_CHECK(Fonts.size() > 10);
    bool HasPath = false;
    for (infra::FontDescriptor const &Font : Fonts) {
        PICTOR_CHECK(!Font.FamilyName.empty());
        if (!Font.SourcePath.empty()) {
            HasPath = true;
        }
    }
    PICTOR_CHECK(HasPath);

    // 匹配: Helvetica 在 macOS 上经系统匹配可达(可能解析为 Helvetica Neue)
    infra::FontMatchRequest Request;
    Request.FamilyName = "Helvetica";
    Request.Weight     = 400;
    infra::FontMatchResult const Match = Provider->matchFont(Request);
    PICTOR_CHECK(!Match.Font.FamilyName.empty());
    PICTOR_CHECK(!Match.IsFallback);

    // 语言回退链: 简体中文回退链非空
    std::vector<infra::FontMatchResult> const Chain = Provider->fallbackChain("zh-Hans");
    PICTOR_CHECK(Chain.size() > 0);
    PICTOR_CHECK(Chain[0].IsFallback);
}
#endif
