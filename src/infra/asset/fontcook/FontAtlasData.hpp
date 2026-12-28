#pragma once
// ============================================================================
// FontAtlasData.hpp — 字体图集资产负载(infra/asset/fontcook 模块)
// ============================================================================
//
// [定位]
//   字体烹饪的可序列化产物: 单张 RGBA8 图集 + 每字形区域/度量表。负载与
//   构建过程解耦 —— 构建器(FontAtlasBuilder.hpp)产出本结构, 序列化后即可
//   作为资产负载落盘/进包; 消费方只需要本头文件即可渲染字形。
//
// [坐标语义]
//   图集像素为 RGBA8(非预乘): 字形 alpha 存入 A 通道, RGB 恒为 255(白字,
//   运行时着色的标准约定)。GlyphEntry 的 AtlasX/Y 为字形内容区(不含
//   Padding 边框)左上角; AdvanceX/BearingX/BearingY 由 FreeType 26.6 定点
//   度量换算为 float 像素 —— Bearing 为位图原点相对笔位置偏移
//   (bitmap_left / bitmap_top), Advance 为水平步进。
//
// [SDF 语义]
//   Mode = Sdf 时 alpha 通道承载 8bit 无符号距离场(127.5 为轮廓, 内部 >,
//   外部 <; FreeType 以 spread 8 扩张位图并同步调整 bearing, 无需额外
//   缩放)。消费方减去 128 即为有符号距离。
//
// [序列化]
//   二进制 ADT 对象:
//   { fontName: string, pixelSize: uint, mode: uint, width: uint,
//     height: uint, rgba: binary,
//     glyphs: [{ codepoint, atlasX, atlasY, atlasWidth, atlasHeight: uint,
//                advanceX, bearingX, bearingY: double }] }
//   反序列化全量界内校验(尺寸上限 16384 / 像素长度精确匹配 / 字形区域界内
//   / 数值有限), 任意输入不崩溃。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::fontcook {

/** @brief 字形光栅化模式。 */
enum class EGlyphRenderMode : uint8_t {
    Normal, ///< 8bit 灰度抗锯齿 alpha 覆盖
    Sdf,    ///< 8bit 无符号有符号距离场(轮廓处 127.5)
};

/** @brief 模式名诊断文本("normal"/"sdf"/"unknown")。 */
[[nodiscard]] constexpr std::string_view glyphRenderModeName(EGlyphRenderMode Mode) noexcept
{
    using namespace std::string_view_literals;
    switch (Mode) {
    case EGlyphRenderMode::Normal: return "normal"sv;
    case EGlyphRenderMode::Sdf:    return "sdf"sv;
    default:                       return "unknown"sv;
    }
}

/** @brief 单字形条目(图集区域 + 度量)。 */
struct PICTOR_CORE_API GlyphEntry {
    uint32_t Codepoint{0};   ///< Unicode 码点
    uint32_t AtlasX{0};      ///< 图集内容区左上角 X
    uint32_t AtlasY{0};      ///< 图集内容区左上角 Y
    uint32_t AtlasWidth{0};  ///< 内容区宽
    uint32_t AtlasHeight{0}; ///< 内容区高
    float AdvanceX{0.0f};    ///< 水平步进(26.6 → float 像素)
    float BearingX{0.0f};    ///< 位图原点水平偏移(bitmap_left, 像素)
    float BearingY{0.0f};    ///< 位图原点垂直偏移(bitmap_top, 像素)
};

/** @brief 字体图集资产负载(可序列化)。 */
struct PICTOR_CORE_API FontAtlasData {
    std::string FontName;              ///< 字族名(FreeType family_name)
    uint32_t PixelSize{0};             ///< 光栅化像素尺寸
    EGlyphRenderMode Mode{EGlyphRenderMode::Normal};
    uint32_t Width{0};                 ///< 图集宽(上限 16384)
    uint32_t Height{0};                ///< 图集高(上限 16384)
    std::vector<uint8_t> Rgba;         ///< RGBA8, 长度 = Width * Height * 4
    std::vector<GlyphEntry> Glyphs;    ///< 去重码点序(首现序), 区域界内
};

/**
 * @brief 序列化为二进制 ADT 字节(确定性: 字段序 = 字节序)。
 * @param Atlas 待序列化负载; 尺寸/像素长度/字形区域/数值有限性不符时返回错误
 * @return 序列化字节
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serializeFontAtlas(FontAtlasData const& Atlas);

/**
 * @brief 从二进制 ADT 字节反序列化(全量界内校验, 截断/越界/类型不符均拒绝)。
 * @param Bytes 序列化字节; 任意内容安全
 * @return 负载; 失败为诊断信息
 */
[[nodiscard]] PICTOR_CORE_API std::expected<FontAtlasData, std::string>
deserializeFontAtlas(std::span<std::byte const> Bytes);

} // namespace infra::fontcook
