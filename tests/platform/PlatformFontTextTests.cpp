// PlatformFontTextTests.cpp — 字体文本后端(FontTextBackend)单元测试.
//
// 覆盖: 字体加载/路径去重/非法输入、整形排版(度量/光标/换行/段落)、
//       字形回退链、光栅化(RGBA8 覆盖)、错误路径.
// 字体来源: 优先经 CoreText 提供者匹配(仅 Apple); 其余平台按常见路径直试,
// 找不到字体时用例直接通过(无字体环境不阻塞 CI).

#include "TestFramework.h"

#include <infra/platform/font/FontTextBackend.hpp>
#include <infra/platform/font/IFontProvider.hpp>
#include <infra/platform/font/SystemFontDiscovery.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace {

using FontTextBackend = infra::platform::FontTextBackend;
using FontHandle = infra::platform::FontHandle;

[[nodiscard]] bool Near(float L, float R) {
    return std::fabs(L - R) <= 1e-3f;
}

/**
 * @brief 定位一个可用的测试字体路径(找不到返回空).
 */
[[nodiscard]] std::string findTestFontPath() {
    // 首选: 系统字体发现(infra 平台层提供者).
    if (auto Provider = infra::platform::createNativeFontProvider()) {
        infra::FontMatchRequest Request;
        Request.FamilyName = "Helvetica";
        Request.Weight = 400;
        if (infra::FontMatchResult const Match = Provider->matchFont(Request);
            !Match.Font.SourcePath.empty() && std::filesystem::exists(Match.Font.SourcePath)) {
            return Match.Font.SourcePath;
        }
    }
    // 兜底: 常见路径直试.
    for (char const* Path : { "/System/Library/Fonts/Helvetica.ttc",
                              "/System/Library/Fonts/STHeiti Light.ttc",
                              "/System/Library/Fonts/Hiragino Sans GB.ttc" }) {
        if (std::filesystem::exists(Path)) {
            return Path;
        }
    }
    return {};
}

/**
 * @brief 定位 CJK 测试字体路径(主字体缺 CJK 字形时作回退; 找不到返回空).
 */
[[nodiscard]] std::string findCjkFontPath() {
    for (char const* Path : { "/System/Library/Fonts/STHeiti Light.ttc",
                              "/System/Library/Fonts/Hiragino Sans GB.ttc",
                              "/System/Library/Fonts/PingFang.ttc" }) {
        if (std::filesystem::exists(Path)) {
            return Path;
        }
    }
    return {};
}

} // namespace

PICTOR_TEST_CASE(PlatformFontTextLoadAndDedup) {
    std::string const Path = findTestFontPath();
    if (Path.empty()) {
        return;   // 无字体环境: 直接通过
    }
    FontTextBackend Backend;
    FontHandle const First = Backend.loadFont(Path);
    PICTOR_CHECK(First.Value != 0);
    PICTOR_CHECK_EQ(Backend.loadFont(Path).Value, First.Value);   // 同路径共享句柄

    // 非法路径: 抛 invalid_argument(空/内嵌 NUL) 或 runtime_error(打不开).
    bool Threw = false;
    try {
        (void)Backend.loadFont("");
    } catch (std::invalid_argument const&) {
        Threw = true;
    }
    PICTOR_CHECK(Threw);

    Threw = false;
    try {
        (void)Backend.layoutText(FontHandle{12345}, U"ab", 16.0f, 1.0f, 0.0f);
    } catch (std::invalid_argument const&) {
        Threw = true;   // 未知句柄
    }
    PICTOR_CHECK(Threw);
}

PICTOR_TEST_CASE(PlatformFontTextLayoutMetrics) {
    std::string const Path = findTestFontPath();
    if (Path.empty()) {
        return;
    }
    FontTextBackend Backend;
    FontHandle const Font = Backend.loadFont(Path);

    // 基础排版: 字形数 = 码点数(纯 ASCII), 度量为正, 光标非空.
    infra::platform::TextLayout const Layout =
        Backend.layoutText(Font, U"Hello", 20.0f, 1.0f, 0.0f);
    PICTOR_CHECK_EQ(Layout.Glyphs.size(), size_t{5});
    PICTOR_CHECK(Layout.Metrics.Width > 0);
    PICTOR_CHECK(Layout.Metrics.Ascent > 0);
    PICTOR_CHECK(Layout.Metrics.Height == Layout.Metrics.LineHeight);
    PICTOR_CHECK(!Layout.Carets.empty());
    PICTOR_CHECK(Layout.PixelSize >= 1);

    // 空文本: 宽 0、高为行高.
    infra::platform::TextLayout const Empty = Backend.layoutText(Font, U"", 20.0f, 1.0f, 0.0f);
    PICTOR_CHECK_EQ(Empty.Glyphs.size(), size_t{0});
    PICTOR_CHECK_EQ(Empty.Metrics.Width, 0.0f);
    PICTOR_CHECK(Near(Empty.Metrics.Height, Empty.Metrics.LineHeight));

    // 像素缩放: 光栅化像素字号翻倍, 逻辑度量不变(排版按逻辑字号, 与参考一致).
    // 26.6 量化: 大字号推进先舍入 1/64 像素再除缩放, 允许 0.2% 相对误差.
    infra::platform::TextLayout const Scaled = Backend.layoutText(Font, U"Hello", 20.0f, 2.0f, 0.0f);
    PICTOR_CHECK(std::fabs(Scaled.Metrics.Width - Layout.Metrics.Width) <=
                 std::max(0.05f, Layout.Metrics.Width * 0.002f));
    PICTOR_CHECK_EQ(Scaled.PixelSize, Layout.PixelSize * 2);
}

PICTOR_TEST_CASE(PlatformFontTextWrapping) {
    std::string const Path = findTestFontPath();
    if (Path.empty()) {
        return;
    }
    FontTextBackend Backend;
    FontHandle const Font = Backend.loadFont(Path);

    // 换行: 空格边界, 约束小于整行宽 → 两行(行高翻倍); 单行首词 "aaa" 本身
    // 超宽 → 超长词允许溢出(参考契约), 行宽大于约束.
    infra::platform::TextLayout const Wrapped =
        Backend.layoutText(Font, U"aaa bbb", 20.0f, 1.0f, 10.0f);
    PICTOR_CHECK(Near(Wrapped.Metrics.Height, Wrapped.Metrics.LineHeight * 2.0f));
    PICTOR_CHECK(Wrapped.Metrics.Width > 10.0f);

    // 换行符/CRLF: 显式两行.
    infra::platform::TextLayout const Newline =
        Backend.layoutText(Font, U"a\nb", 20.0f, 1.0f, 0.0f);
    infra::platform::TextLayout const Crlf =
        Backend.layoutText(Font, U"a\r\nb", 20.0f, 1.0f, 0.0f);
    PICTOR_CHECK(Near(Newline.Metrics.Height, Newline.Metrics.LineHeight * 2.0f));
    PICTOR_CHECK(Near(Crlf.Metrics.Height, Newline.Metrics.Height));
    PICTOR_CHECK_EQ(Newline.Glyphs.size(), size_t{2});
    PICTOR_CHECK_EQ(Crlf.Glyphs.size(), size_t{2});
}

PICTOR_TEST_CASE(PlatformFontTextRasterize) {
    std::string const Path = findTestFontPath();
    if (Path.empty()) {
        return;
    }
    FontTextBackend Backend;
    FontHandle const Font = Backend.loadFont(Path);

    // 'A' 字形: 位图非空, RGBA8 尺寸一致, 存在非零 alpha.
    infra::platform::GlyphBitmap const Bitmap = Backend.rasterizeGlyph(Font.Value, 36, 64);
    PICTOR_CHECK(Bitmap.Width > 0);
    PICTOR_CHECK(Bitmap.Height > 0);
    PICTOR_CHECK_EQ(Bitmap.Pixels.size(), size_t{Bitmap.Width} * Bitmap.Height * 4);
    bool HasCoverage = false;
    for (size_t Index = 3; Index < Bitmap.Pixels.size(); Index += 4) {
        if (Bitmap.Pixels[Index] != 0) {
            HasCoverage = true;
            break;
        }
    }
    PICTOR_CHECK(HasCoverage);

    // 空字形(空格): 零尺寸、无像素.
    infra::platform::GlyphBitmap const Space = Backend.rasterizeGlyph(Font.Value, 3, 64);
    PICTOR_CHECK_EQ(Space.Width, uint32_t{0});
    PICTOR_CHECK_EQ(Space.Height, uint32_t{0});
    PICTOR_CHECK(Space.Pixels.empty());

    // 未知句柄: 抛 invalid_argument.
    bool Threw = false;
    try {
        (void)Backend.rasterizeGlyph(999999, 36, 64);
    } catch (std::invalid_argument const&) {
        Threw = true;
    }
    PICTOR_CHECK(Threw);
}

PICTOR_TEST_CASE(PlatformFontTextFallbackChain) {
    std::string const Primary = findTestFontPath();
    std::string const Cjk = findCjkFontPath();
    if (Primary.empty() || Cjk.empty()) {
        return;   // 缺回退字体环境: 直接通过
    }
    FontTextBackend Backend;
    FontHandle const PrimaryHandle = Backend.loadFont(Primary);
    FontHandle const CjkHandle = Backend.loadFont(Cjk);
    Backend.setFallbackFonts(PrimaryHandle, {CjkHandle});

    // 主字体无中文字形 → 逐簇替换为回退字体.
    infra::platform::TextLayout const Layout =
        Backend.layoutText(PrimaryHandle, U"中文", 20.0f, 1.0f, 0.0f);
    PICTOR_CHECK_EQ(Layout.Glyphs.size(), size_t{2});
    for (infra::platform::PositionedGlyph const& Glyph : Layout.Glyphs) {
        PICTOR_CHECK_EQ(Glyph.Font, CjkHandle.Value);   // 全部来自回退字体
    }
    PICTOR_CHECK(Layout.Metrics.Width > 0);

    // 回退链中不得包含主字体自身.
    bool Threw = false;
    try {
        Backend.setFallbackFonts(PrimaryHandle, {PrimaryHandle});
    } catch (std::invalid_argument const&) {
        Threw = true;
    }
    PICTOR_CHECK(Threw);
}

PICTOR_TEST_CASE(PlatformFontTextInvalidInputs) {
    std::string const Path = findTestFontPath();
    if (Path.empty()) {
        return;
    }
    FontTextBackend Backend;
    FontHandle const Font = Backend.loadFont(Path);

    // 字号/缩放/行宽非法 → invalid_argument.
    auto ExpectThrow = [&](char32_t const* Text, float Size, float Scale, float MaxWidth) {
        bool Threw = false;
        try {
            (void)Backend.layoutText(Font, Text, Size, Scale, MaxWidth);
        } catch (std::invalid_argument const&) {
            Threw = true;
        }
        return Threw;
    };
    PICTOR_CHECK(ExpectThrow(U"ab", 0.0f, 1.0f, 0.0f));
    PICTOR_CHECK(ExpectThrow(U"ab", 300.0f, 1.0f, 0.0f));
    PICTOR_CHECK(ExpectThrow(U"ab", 16.0f, 0.0f, 0.0f));
    PICTOR_CHECK(ExpectThrow(U"ab", 16.0f, 1.0f, -1.0f));
    PICTOR_CHECK(ExpectThrow(U"ab", 16.0f, 1.0f, std::numeric_limits<float>::infinity()));

    // 非法 UTF-32(代理标量)→ invalid_argument.
    char32_t const Surrogate[] = {U'a', 0xD800, U'b'};
    PICTOR_CHECK(ExpectThrow(Surrogate, 16.0f, 1.0f, 0.0f));
}

#if defined(__APPLE__)
PICTOR_TEST_CASE(PlatformFontSystemPathDiscovery) {
    // 系统字体路径发现(__ui SystemFonts 语义): 枚举带路径字体 + 覆盖度打分.
    auto Provider = infra::platform::createNativeFontProvider();
    PICTOR_CHECK(Provider != nullptr);
    infra::platform::SystemFontSet const Set =
        infra::platform::discoverSystemFontPaths(*Provider);
    // CoreText 枚举可用: 至少发现一个文本字体路径且文件存在.
    PICTOR_CHECK(Set.TextFontPaths.size() > 0);
    for (std::string const& Path : Set.TextFontPaths) {
        PICTOR_CHECK(std::filesystem::exists(Path));
    }
    for (std::string const& Path : Set.EmojiFontPaths) {
        PICTOR_CHECK(std::filesystem::exists(Path));
    }

    // 首项 = 拉丁+CJK 全覆盖: 用它排版 "中文A" 不应出现缺字形(notdef).
    FontTextBackend Backend;
    FontHandle const Font = Backend.loadFont(Set.TextFontPaths.front());
    infra::platform::TextLayout const Layout =
        Backend.layoutText(Font, U"中文A", 20.0f, 1.0f, 0.0f);
    PICTOR_CHECK_EQ(Layout.Glyphs.size(), size_t{3});
    for (infra::platform::PositionedGlyph const& Glyph : Layout.Glyphs) {
        PICTOR_CHECK(Glyph.GlyphId != 0);   // 无 notdef
    }
}
#endif
