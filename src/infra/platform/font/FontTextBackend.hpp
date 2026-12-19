// FontTextBackend.hpp — 字体文本后端: 字体文件解析 / 整形 / 光栅化 / 排版.
//
// 低层字体能力(FreeType + HarfBuzz)的封装 —— 原平台层边界("字体解析/整形/
// 光栅化归引擎文字子系统")经用户指示下移至此, 供 UI 框架(caelum)与引擎
// 文字子系统复用:
//   * 字体文件解析: loadFont(路径) → 句柄; 要求可缩放或固定尺寸且带
//     Unicode charmap, 同一路径共享句柄;
//   * 整形: HarfBuzz(每段落单方向推断, 非完整双向段落实现; 缺字形按回退
//     链逐簇替换, 簇与光标偏移均为码点索引);
//   * 光栅化: rasterizeGlyph → RGBA8 覆盖位图(灰度字形 = 白字 alpha,
//     彩色 BGRA 字形直通 RGBA; 固定尺寸字形按最近尺寸读取并缩放);
//   * 排版: layoutText → 逻辑坐标字形(笔位/基线/整形偏移)+ 度量 + 光标簇
//     (换行符/CRLF 分段; 自动换行按空格/制表符/Unicode 空白簇安全边界,
//     超长词允许溢出、不拆簇; 换行共享边界取下游亲和).
//
// 与 IFontManager(系统字体发现)分工: 本后端不发现字体, 也不持有图集/纹理
// —— 位图经 rasterizeGlyph 交给上层自行缓存与上传; 光栅化尺寸按 1/64
// 像素取整, 最小 1/64 像素.
// 线程契约: 单线程(与调用方同线程; 各字体面尺寸状态为过程量).
// 错误模型: 非法参数(句柄/尺寸/编码)与运行时失败(字体打不开/整形失败)
//           抛 infra 异常族(throwInvalidArgumentException 等).
//
// 平台头(FT_/hb_)不出现在本头 —— 实现全部收在 FontTextBackend.cpp.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace infra::platform {

/**
 * @brief 字体句柄(本后端内部分配, 仅值比较; 0 为无效句柄).
 */
struct FontHandle {
    uint64_t Value{};
    friend constexpr bool operator==(FontHandle const&, FontHandle const&) noexcept = default;
};

/**
 * @brief 字形光栅化结果: RGBA8 直通位图(长度 = Width * Height * 4).
 * @note 空字形(空格等)Width/Height 为 0、Pixels 为空;
 *       Bearing 为像素空间, 已按固定尺寸字形的 BitmapScale 换算.
 */
struct GlyphBitmap {
    uint32_t Width{0};
    uint32_t Height{0};
    int32_t BearingX{0};   ///< 位图左缘相对笔位的水平偏移(像素)
    int32_t BearingY{0};   ///< 位图上缘相对基线的垂直偏移(像素)
    bool Colored{false};   ///< 彩色字形(BGRA 直通), 绘制时不做颜色调制
    std::vector<uint8_t> Pixels;
};

/**
 * @brief 排版度量(逻辑单位; 不含斜体/变音符的墨迹外伸).
 */
struct TextMetrics {
    float Width{0};
    float Height{0};
    float Ascent{0};
    float Descent{0};
    float LineHeight{0};
};

/**
 * @brief 光标位置(逻辑单位; Offset 为码点索引).
 */
struct TextCaret {
    uint32_t Offset{0};
    float X{0}, Y{0};
    float Width{0}, Height{0};
};

/**
 * @brief 排好的字形(逻辑单位; 不含位图 —— 由上层经 rasterizeGlyph 取位图
 *        后按 Offset/Bearing 合成绘制矩形).
 * @note Font 为字形所属字体句柄(回退替换时非主字体); GlyphId 为该字体
 *       内部的字形索引; PenX/BaselineY 为字形起始笔位与所在行基线.
 */
struct PositionedGlyph {
    uint64_t Font{0};
    uint32_t GlyphId{0};
    uint32_t Cluster{0};
    float PenX{0};       ///< 字形起始笔位(逻辑)
    float BaselineY{0};  ///< 所在行基线(逻辑; 已含字形行内纵向推进)
    float OffsetX{0};    ///< 整形 x_offset(像素)
    float OffsetY{0};    ///< 整形 y_offset(像素)
};

/**
 * @brief 排版结果(逻辑单位; PixelSize 供上层作光栅化/图集缓存键).
 */
struct TextLayout {
    std::vector<PositionedGlyph> Glyphs;
    TextMetrics Metrics;
    std::vector<TextCaret> Carets;
    uint32_t PixelSize{0};   ///< 光栅化像素字号(26.6 取整, ≥1)
};

/**
 * @brief 字体文本后端: 解析/整形/光栅化/排版(FreeType + HarfBuzz).
 */
class FontTextBackend {
public:
    FontTextBackend();
    ~FontTextBackend() noexcept;

    FontTextBackend(FontTextBackend const&) = delete;
    FontTextBackend& operator=(FontTextBackend const&) = delete;
    FontTextBackend(FontTextBackend&&) noexcept = default;
    FontTextBackend& operator=(FontTextBackend&&) noexcept = default;

    /**
     * @brief 加载字体文件的第零个字体面(可缩放或固定尺寸、Unicode charmap).
     * @param Path 字体文件路径(UTF-8; 非空、不含内嵌 NUL)
     * @return 字体句柄(同路径共享); 打不开/不满足要求时抛运行时异常.
     */
    [[nodiscard]] FontHandle loadFont(std::string_view Path);

    /**
     * @brief 为主字体注册回退链(缺字形时按序尝试).
     * @param Font 本后端加载的字体句柄
     * @param Fallbacks 回退句柄(须属于本后端, 不得包含主字体自身)
     */
    void setFallbackFonts(FontHandle Font, std::vector<FontHandle> Fallbacks);

    /**
     * @brief 为 UTF-32 文本整形并排版(无光栅), 返回逻辑坐标字形/度量/光标.
     * @param Font 主字体句柄
     * @param Text 有效 UTF-32 文本(存储须在调用期间有效; 不含代理标量)
     * @param Size 逻辑字号, 范围 (0, 256]
     * @param PixelScale 逻辑→像素缩放, 须有限且为正; Size*PixelScale ≤ 512 像素
     * @param MaxWidth 自动换行最大逻辑行宽(须有限非负; 0 = 不换行)
     * @return 排版结果; 换行约束变化须重新调用.
     */
    [[nodiscard]] TextLayout layoutText(FontHandle Font, std::u32string_view Text,
                                        float Size, float PixelScale, float MaxWidth);

    /**
     * @brief 光栅化指定字形的第 GlyphId 个字形到 RGBA8 覆盖位图.
     * @param FontValue 字体句柄值(回退字形传其所属句柄)
     * @param GlyphId 字形索引
     * @param PixelSize 光栅化像素字号(26.6 固定点, 须 ≥1; 与排版所用一致)
     * @note 本后端不做缓存; 上层按 (FontValue, GlyphId, PixelSize) 自行缓存.
     */
    [[nodiscard]] GlyphBitmap rasterizeGlyph(uint64_t FontValue, uint32_t GlyphId,
                                             uint32_t PixelSize);

private:
    struct Impl;
    std::unique_ptr<Impl> State;
};

} // namespace infra::platform
