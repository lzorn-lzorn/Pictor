// FontCookTests.cpp — fontcook 契约测试(自包含断言骨架).
//
// 覆盖: FreeType 版本打印 / Normal 模式 Hello 构建(去重/度量/区域/alpha/
// findGlyph) / 确定性(逐字节相同序列化) / SDF 模式(不支持时文档化跳过) /
// 序列化往返与拒收(截断/垃圾/尺寸像素不匹配) / 非法字体字节与空码点表 /
// TTC 集合拒绝 / ASCII 0x20..0x7E 全量打包无重叠。
//
// 字体源: C:\Windows\Fonts\arial.ttf, 缺失时打印 SKIP 并从字体用例提前返回.

#include <infra/asset/font/FontFile.hpp>
#include <infra/asset/fontcook/FontAtlasBuilder.hpp>
#include <infra/asset/fontcook/FontAtlasData.hpp>
#include <infra/serde/SerdeEngineFactory.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "TestHarness.hpp"

using namespace infra::fontcook;
using namespace infra::asset;
using infra::ESerdeBackend;
using infra::SerdeADT;
using infra::SerdeArray;
using infra::SerdeBinary;
using infra::SerdeEngine;
using infra::SerdeObject;
using infra::getEngineFor;

namespace {

constexpr char const* ArialPath = R"(C:\Windows\Fonts\arial.ttf)";

/** @brief 读取 arial.ttf 原始字节; 不可用时打印 SKIP 并返回空。 */
[[nodiscard]] std::vector<uint8_t> readFontBytes()
{
    std::ifstream Input(ArialPath, std::ios::binary);
    if (!Input) {
        std::printf("[SKIP] %s not found\n", ArialPath);
        return {};
    }
    std::vector<uint8_t> Bytes((std::istreambuf_iterator<char>(Input)),
                               std::istreambuf_iterator<char>());
    if (Bytes.empty()) {
        std::printf("[SKIP] %s is empty\n", ArialPath);
        return {};
    }
    return Bytes;
}

/** @brief ASCII 文本 → 码点表(逐字节)。 */
[[nodiscard]] std::vector<uint32_t> codepointsOf(std::string_view Text)
{
    std::vector<uint32_t> Out;
    Out.reserve(Text.size());
    for (unsigned char const Ch : Text) {
        Out.push_back(Ch);
    }
    return Out;
}

/** @brief 区域中心像素 alpha。 */
[[nodiscard]] uint8_t regionCenterAlpha(FontAtlasData const& Atlas, GlyphEntry const& Entry)
{
    uint32_t const X = Entry.AtlasX + Entry.AtlasWidth / 2;
    uint32_t const Y = Entry.AtlasY + Entry.AtlasHeight / 2;
    return Atlas.Rgba[(static_cast<size_t>(Y) * Atlas.Width + X) * 4 + 3];
}

/** @brief 区域内最大 alpha。 */
[[nodiscard]] uint8_t maxRegionAlpha(FontAtlasData const& Atlas, GlyphEntry const& Entry)
{
    uint8_t Max = 0;
    for (uint32_t Y = Entry.AtlasY; Y < Entry.AtlasY + Entry.AtlasHeight; ++Y) {
        for (uint32_t X = Entry.AtlasX; X < Entry.AtlasX + Entry.AtlasWidth; ++X) {
            Max = (std::max)(Max,
                             Atlas.Rgba[(static_cast<size_t>(Y) * Atlas.Width + X) * 4 + 3]);
        }
    }
    return Max;
}

/** @brief 两区域(半开区间)不相交。 */
[[nodiscard]] bool regionsDisjoint(GlyphEntry const& A, GlyphEntry const& B)
{
    uint64_t const AX = A.AtlasX, AY = A.AtlasY, AW = A.AtlasWidth, AH = A.AtlasHeight;
    uint64_t const BX = B.AtlasX, BY = B.AtlasY, BW = B.AtlasWidth, BH = B.AtlasHeight;
    return AX + AW <= BX || BX + BW <= AX || AY + AH <= BY || BY + BH <= AY;
}

/** @brief 负载深比较(全部字段逐项)。 */
[[nodiscard]] bool sameAtlas(FontAtlasData const& A, FontAtlasData const& B)
{
    if (A.FontName != B.FontName || A.PixelSize != B.PixelSize || A.Mode != B.Mode
        || A.Width != B.Width || A.Height != B.Height || A.Rgba != B.Rgba
        || A.Glyphs.size() != B.Glyphs.size()) {
        return false;
    }
    for (size_t Index = 0; Index < A.Glyphs.size(); ++Index) {
        GlyphEntry const& Left = A.Glyphs[Index];
        GlyphEntry const& Right = B.Glyphs[Index];
        if (Left.Codepoint != Right.Codepoint || Left.AtlasX != Right.AtlasX
            || Left.AtlasY != Right.AtlasY || Left.AtlasWidth != Right.AtlasWidth
            || Left.AtlasHeight != Right.AtlasHeight || Left.AdvanceX != Right.AdvanceX
            || Left.BearingX != Right.BearingX || Left.BearingY != Right.BearingY) {
            return false;
        }
    }
    return true;
}

} // namespace

// ========================= 环境 =========================

TEST_CASE(FreeTypeVersion)
{
    FT_Library Library = nullptr;
    REQUIRE(FT_Init_FreeType(&Library) == 0);
    FT_Int Major = 0, Minor = 0, Patch = 0;
    FT_Library_Version(Library, &Major, &Minor, &Patch);
    std::printf("FreeType version: %d.%d.%d (SDF compile-time: %s)\n", Major, Minor, Patch,
                (Major > 2 || (Major == 2 && Minor >= 11)) ? "available" : "unavailable");
    FT_Done_FreeType(Library);
}

// ========================= Normal 构建 =========================

TEST_CASE(BuildAtlasNormalHello)
{
    std::vector<uint8_t> const FontBytes = readFontBytes();
    if (FontBytes.empty()) {
        return;
    }
    // "Hello!" = 6 字符, 'l' 去重 → 5 字形(去重保留首现序)
    std::vector<uint32_t> const Codepoints = codepointsOf("Hello!");
    FontAtlasBuildOptions Options; // Normal / 32px / Padding 2
    auto Result = buildFontAtlas(FontBytes, Codepoints, Options);
    REQUIRE(Result.has_value());
    FontAtlasData const& Atlas = *Result;
    std::printf("fontName=%s atlas=%ux%u mode=%s\n", Atlas.FontName.c_str(),
                Atlas.Width, Atlas.Height,
                std::string(glyphRenderModeName(Atlas.Mode)).c_str());
    CHECK(Atlas.Width > 0);
    CHECK(Atlas.Height > 0);
    CHECK(!Atlas.FontName.empty());
    CHECK_EQ(Atlas.PixelSize, 32u);
    CHECK_EQ(Atlas.Mode, EGlyphRenderMode::Normal);
    CHECK_EQ(Atlas.Rgba.size(), static_cast<size_t>(Atlas.Width) * Atlas.Height * 4);
    CHECK_EQ(Atlas.Glyphs.size(), size_t{5});

    size_t LCount = 0;
    for (GlyphEntry const& Entry : Atlas.Glyphs) {
        CHECK(Entry.Codepoint == 'H' || Entry.Codepoint == 'e' || Entry.Codepoint == 'l'
              || Entry.Codepoint == 'o' || Entry.Codepoint == '!');
        CHECK(Entry.AdvanceX > 0.0f);
        CHECK(std::isfinite(Entry.BearingX) && std::isfinite(Entry.BearingY));
        CHECK(static_cast<uint64_t>(Entry.AtlasX) + Entry.AtlasWidth <= Atlas.Width);
        CHECK(static_cast<uint64_t>(Entry.AtlasY) + Entry.AtlasHeight <= Atlas.Height);
        // 区域 alpha 内容: 中心像素可能落在字腔(如 'o')为 0, 至少要求区域内
        // 存在非零像素(覆盖有内容)
        uint8_t const Center = regionCenterAlpha(Atlas, Entry);
        CHECK(Center <= 255);
        CHECK(maxRegionAlpha(Atlas, Entry) > 0);
        if (Entry.Codepoint == 'l') {
            ++LCount;
        }
    }
    CHECK_EQ(LCount, size_t{1});

    for (char const Ch : std::string_view{"Hello!"}) {
        GlyphEntry const* Found = findGlyph(Atlas, static_cast<uint32_t>(Ch));
        REQUIRE(Found != nullptr);
        CHECK_EQ(Found->Codepoint, static_cast<uint32_t>(Ch));
    }
    CHECK(findGlyph(Atlas, 'z') == nullptr);
    CHECK(findGlyph(Atlas, 0x4E2D) == nullptr);
}

TEST_CASE(BuildAtlasDeterministic)
{
    std::vector<uint8_t> const FontBytes = readFontBytes();
    if (FontBytes.empty()) {
        return;
    }
    std::vector<uint32_t> const Codepoints = codepointsOf("Hello!");
    FontAtlasBuildOptions Options;
    auto First = buildFontAtlas(FontBytes, Codepoints, Options);
    auto Second = buildFontAtlas(FontBytes, Codepoints, Options);
    REQUIRE(First.has_value());
    REQUIRE(Second.has_value());
    CHECK(sameAtlas(*First, *Second));
    auto BytesFirst = serializeFontAtlas(*First);
    auto BytesSecond = serializeFontAtlas(*Second);
    REQUIRE(BytesFirst.has_value());
    REQUIRE(BytesSecond.has_value());
    CHECK(*BytesFirst == *BytesSecond);
    // 真实负载往返
    auto Restored = deserializeFontAtlas(*BytesFirst);
    REQUIRE(Restored.has_value());
    CHECK(sameAtlas(*First, *Restored));
}

// ========================= SDF =========================

TEST_CASE(BuildAtlasSdf)
{
    std::vector<uint8_t> const FontBytes = readFontBytes();
    if (FontBytes.empty()) {
        return;
    }
    std::vector<uint32_t> const Codepoints = codepointsOf("AB");
    FontAtlasBuildOptions Options;
    Options.Mode = EGlyphRenderMode::Sdf;
    auto Result = buildFontAtlas(FontBytes, Codepoints, Options);
    if (!Result.has_value()) {
        // 文档化跳过: 旧版 FreeType / 缺 SDF 渲染器
        std::printf("[SKIP] SDF unsupported by this FreeType build: %s\n",
                    Result.error().c_str());
        CHECK(Result.error().find("SDF") != std::string::npos);
        return;
    }
    FontAtlasData const& Atlas = *Result;
    CHECK_EQ(Atlas.Mode, EGlyphRenderMode::Sdf);
    CHECK(Atlas.Width > 0);
    CHECK(Atlas.Height > 0);
    CHECK_EQ(Atlas.Rgba.size(), static_cast<size_t>(Atlas.Width) * Atlas.Height * 4);
    CHECK_EQ(Atlas.Glyphs.size(), size_t{2});
    for (GlyphEntry const& Entry : Atlas.Glyphs) {
        CHECK(Entry.AdvanceX > 0.0f);
        CHECK(std::isfinite(Entry.BearingX) && std::isfinite(Entry.BearingY));
        CHECK(static_cast<uint64_t>(Entry.AtlasX) + Entry.AtlasWidth <= Atlas.Width);
        CHECK(static_cast<uint64_t>(Entry.AtlasY) + Entry.AtlasHeight <= Atlas.Height);
        // alpha ∈ [0,255](uint8 恒成立, 此处同时确认区域有内容)
        CHECK(maxRegionAlpha(Atlas, Entry) > 0);
    }
    std::printf("SDF atlas: %ux%u, glyph region[0]=%ux%u\n", Atlas.Width, Atlas.Height,
                Atlas.Glyphs[0].AtlasWidth, Atlas.Glyphs[0].AtlasHeight);
}

// ========================= 序列化 =========================

TEST_CASE(SerializeRoundtripAndRejections)
{
    // 手构造负载(不依赖字体文件)
    FontAtlasData Atlas;
    Atlas.FontName = "TestFont";
    Atlas.PixelSize = 16;
    Atlas.Mode = EGlyphRenderMode::Normal;
    Atlas.Width = 2;
    Atlas.Height = 1;
    Atlas.Rgba = {255, 255, 255, 128, 255, 255, 255, 200};
    Atlas.Glyphs = {
        {0x41, 0, 0, 1, 1, 8.0f, 1.0f, 12.0f},
        {0x42, 1, 0, 1, 1, 8.5f, 0.0f, 12.0f},
    };

    auto Bytes = serializeFontAtlas(Atlas);
    REQUIRE(Bytes.has_value());
    auto Restored = deserializeFontAtlas(*Bytes);
    REQUIRE(Restored.has_value());
    CHECK(sameAtlas(Atlas, *Restored));

    // 截断拒绝
    std::vector<std::byte> Truncated = *Bytes;
    Truncated.resize(Truncated.size() / 2);
    CHECK(!deserializeFontAtlas(Truncated).has_value());

    // 垃圾字节拒绝(0xFF = 未知标签)
    std::vector<std::byte> Garbage(64, std::byte{0xFF});
    CHECK(!deserializeFontAtlas(Garbage).has_value());

    // 序列化端: 尺寸 × 4 与像素长度不符拒绝
    FontAtlasData Bad = Atlas;
    Bad.Rgba.resize(4); // 期望 2*1*4 = 8
    CHECK(!serializeFontAtlas(Bad).has_value());

    // 反序列化端: 结构合法但 rgba 长度 != w*h*4 拒绝
    SerdeObject Object;
    Object.emplace_back("fontName", SerdeADT{std::string{"X"}});
    Object.emplace_back("pixelSize", SerdeADT{uint64_t{16}});
    Object.emplace_back("mode", SerdeADT{uint64_t{0}});
    Object.emplace_back("width", SerdeADT{uint64_t{2}});
    Object.emplace_back("height", SerdeADT{uint64_t{2}});
    Object.emplace_back("rgba", SerdeADT{SerdeBinary(4, std::byte{0})});
    Object.emplace_back("glyphs", SerdeADT{SerdeArray{}});
    SerdeEngine* Engine = getEngineFor(ESerdeBackend::Binary);
    REQUIRE(Engine != nullptr);
    auto Crafted = Engine->serializeBytes(SerdeADT{std::move(Object)});
    REQUIRE(Crafted.has_value());
    CHECK(!deserializeFontAtlas(*Crafted).has_value());
}

// ========================= 错误路径 =========================

TEST_CASE(RejectInvalidFontEmptyCodepointsTtc)
{
    std::vector<uint32_t> const Codepoints{'A'};
    FontAtlasBuildOptions Options;

    // 垃圾字体字节
    std::vector<uint8_t> Garbage(1024, 0xCD);
    CHECK(!loadFontFromMemory(Garbage).has_value());
    CHECK(!buildFontAtlas(Garbage, Codepoints, Options).has_value());

    // 空码点表(需真实字体)
    std::vector<uint8_t> const FontBytes = readFontBytes();
    if (FontBytes.empty()) {
        return;
    }
    auto Empty = buildFontAtlas(FontBytes, std::span<uint32_t const>{}, Options);
    CHECK(!Empty.has_value());
    if (!Empty.has_value()) {
        CHECK(Empty.error().find("empty") != std::string::npos);
    }

    // 伪造最小 TTC 集合头('ttcf' + numFonts=2; loadFontFromMemory 只校验
    // 偏移表界内, 不解析内部字体)
    std::vector<uint8_t> Ttc(24, 0);
    Ttc[0] = 't'; Ttc[1] = 't'; Ttc[2] = 'c'; Ttc[3] = 'f';
    Ttc[4] = 0; Ttc[5] = 1; Ttc[6] = 0; Ttc[7] = 0;    // version 0x00010000
    Ttc[8] = 0; Ttc[9] = 0; Ttc[10] = 0; Ttc[11] = 2;  // numFonts = 2
    auto TtcLoaded = loadFontFromMemory(Ttc);
    REQUIRE(TtcLoaded.has_value());
    CHECK_EQ(TtcLoaded->Format, EFontFormat::Ttc);
    auto TtcBuilt = buildFontAtlas(Ttc, Codepoints, Options);
    CHECK(!TtcBuilt.has_value());
    if (!TtcBuilt.has_value()) {
        CHECK(TtcBuilt.error().find("collection") != std::string::npos);
    }
}

// ========================= 全量可打印 ASCII =========================

TEST_CASE(BuildAtlasPrintableAsciiNoOverlap)
{
    std::vector<uint8_t> const FontBytes = readFontBytes();
    if (FontBytes.empty()) {
        return;
    }
    std::vector<uint32_t> Codepoints;
    for (uint32_t Codepoint = 0x20; Codepoint <= 0x7E; ++Codepoint) {
        Codepoints.push_back(Codepoint);
    }
    FontAtlasBuildOptions Options;
    auto Result = buildFontAtlas(FontBytes, Codepoints, Options);
    REQUIRE(Result.has_value());
    FontAtlasData const& Atlas = *Result;
    CHECK(Atlas.Width <= 4096);
    CHECK(Atlas.Height <= 4096);
    CHECK_EQ(Atlas.Glyphs.size(), size_t{95});
    for (size_t Index = 0; Index < Atlas.Glyphs.size(); ++Index) {
        GlyphEntry const& Entry = Atlas.Glyphs[Index];
        CHECK(Entry.Codepoint >= 0x20 && Entry.Codepoint <= 0x7E);
        CHECK(static_cast<uint64_t>(Entry.AtlasX) + Entry.AtlasWidth <= Atlas.Width);
        CHECK(static_cast<uint64_t>(Entry.AtlasY) + Entry.AtlasHeight <= Atlas.Height);
        for (size_t Other = Index + 1; Other < Atlas.Glyphs.size(); ++Other) {
            CHECK(regionsDisjoint(Entry, Atlas.Glyphs[Other]));
        }
        if (Entry.Codepoint != 0x20) { // 空格 = 空字形 1x1 透明占位
            CHECK(maxRegionAlpha(Atlas, Entry) > 0);
        }
    }
}
