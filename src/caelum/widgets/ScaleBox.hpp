// ScaleBox.hpp — 缩放框(规格 ScaleBox): 单子内容 + 渲染缩放.
//
// 缩放经子控件的渲染变换实现(只影响绘制与命中, 不影响布局 —— 与规格
// "渲染变换不影响布局" 语义一致).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

// 拉伸模式(规格 ScaleStretch).
enum class EScaleStretch : uint8_t {
    None,    // 按 scale 字段
    Uniform, // 等比适配(统一系数)
    Fill,    // 分别按轴拉伸
};

// 拉伸方向(规格 StretchDirection).
enum class EStretchDirection : uint8_t {
    Both,
    Horizontal,
    Vertical,
};

class PICTOR_CORE_API ScaleBox : public ContentWidget
{
public:
    ScaleBox() = default;

    void setScale(Vec2f Value);
    [[nodiscard]] Vec2f scale() const noexcept { return Scale; }
    void setStretch(EScaleStretch Value);
    [[nodiscard]] EScaleStretch stretch() const noexcept { return Stretch; }
    void setStretchDirection(EStretchDirection Value);
    [[nodiscard]] EStretchDirection stretchDirection() const noexcept { return Direction; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;

private:
    Vec2f Scale{1, 1};
    EScaleStretch Stretch{EScaleStretch::None};
    EStretchDirection Direction{EStretchDirection::Both};
};

} // namespace caelum::ui
