#pragma once
// ============================================================================
// FontAtlasBuilder.hpp — 字体图集构建(字形光栅化 + 图集打包 + 可选 SDF)
// ============================================================================
//
// [定位]
//   字体烹饪的构建器: 输入字体文件字节与码点表, 输出可序列化的
//   FontAtlasData 负载。构建为纯确定性函数(FreeType 固定参数, 无时间戳/
//   无随机), 相同输入恒产出逐字节相同的图集与度量。构建路径内部持有
//   FreeType 库/面句柄的 RAII 守卫, 任何错误路径无泄漏。
//
// [光栅化路径]
//   Normal — FT_Load_Char(FT_LOAD_RENDER): 8bit 灰度抗锯齿 alpha;
//   Sdf    — FT_Load_Char(FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT |
//            FT_LOAD_NO_BITMAP) 后 FT_Render_Glyph(FT_RENDER_MODE_SDF):
//            8bit 无符号距离场(位图四周各扩张 spread=8, bitmap_left/top
//            已由 FreeType 同步调整, 度量直接可用)。旧版 FreeType(< 2.11)
//            或缺 SDF 渲染器时返回明确错误。
//
// [度量]
//   AdvanceX = slot->advance.x / 64(26.6 → float 像素);
//   BearingX/Y = bitmap_left / bitmap_top(像素)。SDF 下 spread 扩张已计入
//   bearing, 内容区即含距离场边框, 消费方无需再补偿。

#include <infra/common/Export.hpp>
#include <infra/asset/fontcook/FontAtlasData.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace infra::fontcook {

/** @brief 图集构建选项。 */
struct PICTOR_CORE_API FontAtlasBuildOptions {
    uint32_t PixelSize{32};                    ///< 光栅化像素尺寸(0 视为错误)
    EGlyphRenderMode Mode{EGlyphRenderMode::Normal};
    uint32_t Padding{2};                       ///< 图集槽位四周留白像素
};

/**
 * @brief 构建字体图集负载。
 * @param FontBytes 字体文件原始字节(ttf/otf/woff; 集合 TTC 不支持); 调用期间
 *        必须保持有效
 * @param Codepoints 待光栅化码点表; 去重(保留首现序), 空表返回错误
 * @param Options 构建选项
 * @return 图集负载; 失败为诊断信息(无资源泄漏)
 */
[[nodiscard]] PICTOR_CORE_API std::expected<FontAtlasData, std::string> buildFontAtlas(
    std::span<uint8_t const> FontBytes,
    std::span<uint32_t const> Codepoints,
    FontAtlasBuildOptions const& Options);

/**
 * @brief 线性查找码点对应字形条目。
 * @param Atlas 图集负载
 * @param Codepoint 目标码点
 * @return 条目指针; 不存在返回 nullptr
 */
[[nodiscard]] PICTOR_CORE_API GlyphEntry const* findGlyph(
    FontAtlasData const& Atlas, uint32_t Codepoint);

} // namespace infra::fontcook
