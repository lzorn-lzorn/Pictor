// ============================================================================
// FontAtlasBuilder.cpp — 字体图集构建实现(FreeType 光栅化 + 图集打包)
// ============================================================================
//
// 实现要点:
//   * 容器校验复用 infra::asset::loadFontFromMemory(TTC 集合显式拒绝);
//   * FreeType 库/面句柄 RAII 守卫, 所有错误路径自动释放, 无泄漏;
//   * Normal: FT_LOAD_RENDER 一次加载即渲染; SDF: 无 hint 加载轮廓后
//     FT_Render_Glyph(FT_RENDER_MODE_SDF)(FreeType ≥ 2.11 才存在渲染器,
//     编译期版本守卫 + 运行期错误码双层兜底);
//   * 灰度/距离场位图 → RGBA8 白字(alpha = 位图值, RGB = 255); 空字形
//     (如空格)以 1x1 透明占位, 保证打包器可受理;
//   * 度量: AdvanceX = slot->advance.x / 64, BearingX/Y = bitmap_left/top;
//   * 打包经 infra::cooktexture::packAtlas(Extrude = true), 区域按名称
//     (十进制码点串)回映射到去重码点序。

#include <infra/asset/fontcook/FontAtlasBuilder.hpp>

#include <infra/asset/cooktexture/AtlasPacker.hpp>
#include <infra/asset/font/FontFile.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <cstdio>
#include <set>
#include <string>
#include <utility>

namespace infra::fontcook {

using infra::asset::EFontFormat;
using infra::asset::FontFile;
using infra::asset::loadFontFromMemory;
using infra::cooktexture::AtlasImage;
using infra::cooktexture::AtlasPackOptions;
using infra::cooktexture::AtlasRegion;
using infra::cooktexture::ImageBuffer;
using infra::cooktexture::packAtlas;

namespace {

// SDF 渲染器自 FreeType 2.11 起提供(编译期守卫)
constexpr bool FreeTypeHasSdf =
#if FREETYPE_MAJOR > 2 || (FREETYPE_MAJOR == 2 && FREETYPE_MINOR >= 11)
    true;
#else
    false;
#endif

/** @brief FreeType 库句柄 RAII 守卫。 */
struct FreeTypeLibraryGuard {
    FT_Library Handle{nullptr};
    ~FreeTypeLibraryGuard()
    {
        if (Handle != nullptr) {
            FT_Done_FreeType(Handle);
        }
    }
};

/** @brief FreeType 面句柄 RAII 守卫。 */
struct FaceGuard {
    FT_Face Handle{nullptr};
    ~FaceGuard()
    {
        if (Handle != nullptr) {
            FT_Done_Face(Handle);
        }
    }
};

/** @brief 码点诊断文本("U+0041")。 */
[[nodiscard]] std::string formatCodepoint(uint32_t Codepoint)
{
    char Buffer[16];
    std::snprintf(Buffer, sizeof(Buffer), "U+%04X", Codepoint);
    return Buffer;
}

/** @brief FreeType 错误诊断(错误码 + 描述)。 */
[[nodiscard]] std::string describeFreeTypeError(FT_Error Error)
{
    char const* const Text = FT_Error_String(Error);
    return "error " + std::to_string(Error) + (Text != nullptr ? " (" + std::string(Text) + ")" : "");
}

/** @brief 灰度位图 → RGBA8 白字图像(alpha = 位图值, RGB = 255)。 */
[[nodiscard]] std::expected<ImageBuffer, std::string> convertBitmapToRgba(FT_Bitmap const& Bitmap)
{
    uint32_t const Width = static_cast<uint32_t>(Bitmap.width);
    uint32_t const Height = static_cast<uint32_t>(Bitmap.rows);
    if (Bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
        return std::unexpected("fontcook: unexpected bitmap pixel mode "
                               + std::to_string(Bitmap.pixel_mode) + " (expected gray)");
    }
    ImageBuffer Image;
    if (Width == 0 || Height == 0) {
        // 空字形(无轮廓, 如空格): 1x1 透明占位, 保证打包器可受理
        Image.Width = 1;
        Image.Height = 1;
        Image.Pixels = {0, 0, 0, 0};
        return Image;
    }
    if (Bitmap.pitch <= 0 || static_cast<uint32_t>(Bitmap.pitch) < Width) {
        return std::unexpected("fontcook: invalid bitmap pitch");
    }
    Image.Width = Width;
    Image.Height = Height;
    Image.Pixels.assign(static_cast<size_t>(Width) * Height * 4, 0);
    for (uint32_t Row = 0; Row < Height; ++Row) {
        uint8_t const* Source = Bitmap.buffer + static_cast<size_t>(Row) * Bitmap.pitch;
        uint8_t* Dest = Image.Pixels.data() + static_cast<size_t>(Row) * Width * 4;
        for (uint32_t Col = 0; Col < Width; ++Col) {
            Dest[Col * 4 + 0] = 255;
            Dest[Col * 4 + 1] = 255;
            Dest[Col * 4 + 2] = 255;
            Dest[Col * 4 + 3] = Source[Col];
        }
    }
    return Image;
}

} // namespace

// ========================= 构建 =========================

std::expected<FontAtlasData, std::string> buildFontAtlas(
    std::span<uint8_t const> FontBytes,
    std::span<uint32_t const> Codepoints,
    FontAtlasBuildOptions const& Options)
{
    if (Codepoints.empty()) {
        return std::unexpected("fontcook: buildFontAtlas: empty codepoint list");
    }
    if (Options.PixelSize == 0) {
        return std::unexpected("fontcook: buildFontAtlas: pixel size must be > 0");
    }

    // ① 容器校验: 结构合法且为单字体(集合不支持)
    std::expected<FontFile, std::string> Loaded = loadFontFromMemory(FontBytes);
    if (!Loaded) {
        return std::unexpected(std::move(Loaded.error()));
    }
    if (Loaded->Format == EFontFormat::Ttc) {
        return std::unexpected("fontcook: collection fonts not supported (v1)");
    }

    // ② 码点去重(保留首现序)
    std::vector<uint32_t> Unique;
    Unique.reserve(Codepoints.size());
    std::set<uint32_t> Seen;
    for (uint32_t const Codepoint : Codepoints) {
        if (Seen.insert(Codepoint).second) {
            Unique.push_back(Codepoint);
        }
    }

    // ③ FreeType 初始化(RAII 释放)
    FT_Library Library = nullptr;
    if (FT_Init_FreeType(&Library) != 0) {
        return std::unexpected("fontcook: FT_Init_FreeType failed");
    }
    FreeTypeLibraryGuard LibraryGuard{Library};

    FT_Face Face = nullptr;
    if (FT_New_Memory_Face(Library, Loaded->Bytes.data(),
                           static_cast<FT_Long>(Loaded->Bytes.size()), 0, &Face) != 0) {
        return std::unexpected("fontcook: FT_New_Memory_Face failed "
                               "(unsupported or corrupt font data)");
    }
    FaceGuard FaceGuard{Face};

    if (FT_Select_Charmap(Face, FT_ENCODING_UNICODE) != 0) {
        return std::unexpected("fontcook: font has no Unicode charmap");
    }
    if (FT_Set_Pixel_Sizes(Face, 0, Options.PixelSize) != 0) {
        return std::unexpected("fontcook: FT_Set_Pixel_Sizes failed");
    }

    // ④ 逐码点光栅化(灰度/距离场 → RGBA8 白字)
    bool const UseSdf = Options.Mode == EGlyphRenderMode::Sdf;
    if (UseSdf && !FreeTypeHasSdf) {
        return std::unexpected("fontcook: SDF rendering unsupported by this FreeType "
                               "build (needs 2.11 or newer)");
    }

    std::vector<GlyphEntry> Glyphs;
    Glyphs.reserve(Unique.size());
    std::vector<std::pair<std::string, ImageBuffer>> Images;
    Images.reserve(Unique.size());

    for (uint32_t const Codepoint : Unique) {
        FT_Error Error = 0;
        if (UseSdf) {
            // 距离场要求无 hint 轮廓: 加载不渲染, 再以 SDF 模式渲染
            Error = FT_Load_Char(Face, Codepoint,
                                 FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_BITMAP);
            if (Error == 0) {
                Error = FT_Render_Glyph(Face->glyph, FT_RENDER_MODE_SDF);
            }
            if (Error != 0) {
                return std::unexpected("fontcook: SDF rendering unsupported "
                                       "(FT_Render_Glyph failed for " + formatCodepoint(Codepoint)
                                       + ": " + describeFreeTypeError(Error) + ")");
            }
        }
        else {
            Error = FT_Load_Char(Face, Codepoint, FT_LOAD_RENDER);
            if (Error != 0) {
                return std::unexpected("fontcook: FT_Load_Char failed for "
                                       + formatCodepoint(Codepoint) + ": "
                                       + describeFreeTypeError(Error));
            }
        }

        std::expected<ImageBuffer, std::string> Converted =
            convertBitmapToRgba(Face->glyph->bitmap);
        if (!Converted) {
            return std::unexpected(std::move(Converted.error()));
        }

        GlyphEntry Entry;
        Entry.Codepoint = Codepoint;
        Entry.AdvanceX = static_cast<float>(Face->glyph->advance.x) / 64.0f;
        Entry.BearingX = static_cast<float>(Face->glyph->bitmap_left);
        Entry.BearingY = static_cast<float>(Face->glyph->bitmap_top);
        Glyphs.push_back(Entry);
        Images.emplace_back(std::to_string(Codepoint), std::move(*Converted));
    }

    // ⑤ 图集打包(Extrude = true, 槽位 Padding 由选项给定)
    AtlasPackOptions PackOptions;
    PackOptions.Padding = Options.Padding;
    PackOptions.MaxWidth = 4096;
    PackOptions.MaxHeight = 4096;
    PackOptions.Extrude = true;
    std::expected<AtlasImage, std::string> Packed = packAtlas(Images, PackOptions);
    if (!Packed) {
        return std::unexpected(std::move(Packed.error()));
    }

    // ⑥ 打包区域按名称(十进制码点串)回映射到去重码点序
    FontAtlasData Result;
    Result.FontName = Face->family_name != nullptr ? Face->family_name : "";
    Result.PixelSize = Options.PixelSize;
    Result.Mode = Options.Mode;
    Result.Width = Packed->Width;
    Result.Height = Packed->Height;
    Result.Rgba = std::move(Packed->Rgba);
    Result.Glyphs = std::move(Glyphs);
    for (GlyphEntry& Entry : Result.Glyphs) {
        std::string const Name = std::to_string(Entry.Codepoint);
        AtlasRegion const* Region = nullptr;
        for (AtlasRegion const& Candidate : Packed->Regions) {
            if (Candidate.Name == Name) {
                Region = &Candidate;
                break;
            }
        }
        if (Region == nullptr) {
            return std::unexpected("fontcook: internal error: packed region missing for "
                                   + formatCodepoint(Entry.Codepoint));
        }
        Entry.AtlasX = Region->X;
        Entry.AtlasY = Region->Y;
        Entry.AtlasWidth = Region->Width;
        Entry.AtlasHeight = Region->Height;
    }
    return Result;
}

// ========================= 查找 =========================

GlyphEntry const* findGlyph(FontAtlasData const& Atlas, uint32_t Codepoint)
{
    for (GlyphEntry const& Entry : Atlas.Glyphs) {
        if (Entry.Codepoint == Codepoint) {
            return &Entry;
        }
    }
    return nullptr;
}

} // namespace infra::fontcook
