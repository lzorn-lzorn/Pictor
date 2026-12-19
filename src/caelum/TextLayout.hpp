// TextLayout.hpp — 文本排版结果(__ui TextLayout 的收编).
//
// 拥有 UTF-32 整形后的字形四边形、度量与簇边界光标数据; 图集纹理引用仅
// 在创建排版的 FontService 存活期间有效. 与参考实现一致:
//   * TextGlyph::Cluster / TextCaret::Offset 均为文本中的码点索引;
//   * 度量基于字形推进距离, 不含斜体/变音符的墨迹外伸;
//   * 不额外生成逐码点或连字内部的光标位置;
//   * 换行约束变化须经 FontService::createTextLayout 重新创建排版.

#pragma once

#include <caelum/DrawList.hpp>
#include <caelum/Math.hpp>

#include <cstdint>
#include <vector>

namespace caelum::ui {

/**
 * @brief 字形四边形(逻辑坐标; 相对排版原点).
 * @note Colored = 彩色字形(直通), 绘制时不做颜色调制.
 */
struct TextGlyph
{
    TextureHandle Texture;
    Rect Bounds;
    Rect UV;
    uint32_t Cluster{};
    bool Colored{};
};

/**
 * @brief 排版度量(逻辑单位).
 */
struct TextMetrics
{
    float Width{}, Height{}, Ascent{}, Descent{}, LineHeight{};
};

/**
 * @brief 光标位置(逻辑坐标; Offset 为码点索引).
 */
struct TextCaret
{
    uint32_t Offset{};
    Rect Bounds;
};

/**
 * @brief 文本排版: 字形 + 度量 + 光标.
 */
struct TextLayout
{
    std::vector<TextGlyph> Glyphs;
    TextMetrics Metrics;
    std::vector<TextCaret> Carets;

    // 仅缓存分配区域; 字形与光标坐标仍为局部坐标.
    void arrange(Rect Bounds) noexcept { Allocation = Bounds; }
    [[nodiscard]] Rect bounds() const noexcept { return Allocation; }

    /**
     * @brief 命中测试: 返回码点索引表示的簇边界(也可返回文本末尾).
     * @note 取光标矩形垂直中心距最近者, 并列时取水平距离最小.
     */
    [[nodiscard]] uint32_t hitTest(Point Position) const noexcept;

    /**
     * @brief 把偏移限制到范围并向不大于该偏移的簇边界吸附.
     * @note 换行处的共享边界采用下游亲和性, 即选择下一行的光标位置.
     * @return 对应簇边界在局部逻辑坐标下的光标矩形.
     */
    [[nodiscard]] Rect getCaretRect(uint32_t Offset) const noexcept;

private:
    Rect Allocation{};
};

} // namespace caelum::ui
