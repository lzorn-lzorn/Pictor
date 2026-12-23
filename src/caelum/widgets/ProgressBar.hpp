// ProgressBar.hpp — 进度条(规格 ProgressBar): 轨道 + 填充 + 可选文本.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

#include <string>

namespace caelum::ui {

class PICTOR_CORE_API ProgressBar : public LeafWidget {
public:
    ProgressBar() = default;

    // 范围与当前值(值越界夹取).
    void setRange(float Min, float Max);
    void setMin(float Value) { setRange(Value, Max); }
    void setMax(float Value) { setRange(Min, Value); }
    [[nodiscard]] float minValue() const noexcept { return Min; }
    [[nodiscard]] float maxValue() const noexcept { return Max; }
    void setValue(float Value);
    [[nodiscard]] float value() const noexcept { return Value; }

    // 不确定进度(占位: 无帧推进时静态 1/3 填充).
    void setIndeterminate(bool Value);
    [[nodiscard]] bool isIndeterminate() const noexcept { return Indeterminate; }

    // 方向.
    void setVertical(bool Value);
    [[nodiscard]] bool isVertical() const noexcept { return Vertical; }

    // 是否显示百分比文本.
    void setShowText(bool Value);
    [[nodiscard]] bool isShowText() const noexcept { return ShowText; }

    // 颜色.
    void setBarColor(Color Value);
    [[nodiscard]] Color barColor() const noexcept { return BarColor; }
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return TrackColor; }

    // 固有尺寸(布局未约束时使用).
    void setPreferredSize(Vec2f Value);
    [[nodiscard]] Vec2f preferredSize() const noexcept { return PreferredSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    void describe(AccessibilityNode& Node) const override;

private:
    float Min{0};
    float Max{100};
    float Value{0};
    bool Indeterminate{false};
    bool Vertical{false};
    bool ShowText{true};
    Color BarColor{0.25f, 0.63f, 1.0f, 1.0f};
    Color TrackColor{0.16f, 0.16f, 0.16f, 1.0f};
    Vec2f PreferredSize{160, 16};
};

} // namespace caelum::ui
