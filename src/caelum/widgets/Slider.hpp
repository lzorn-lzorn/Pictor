// Slider.hpp — 滑块(规格 Slider): 范围/步进/拖动捕获/键盘.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class PICTOR_CORE_API Slider : public LeafWidget {
public:
    using ChangeCallback = Delegate<void(float)>;
    using CommitCallback = Delegate<void(float)>;

    Slider();

    // 范围与当前值(越界夹取; 校验要求 min < max).
    void setRange(float Min, float Max);
    void setMin(float Value) { setRange(Value, Max); }
    void setMax(float Value) { setRange(Min, Value); }
    [[nodiscard]] float minValue() const noexcept { return Min; }
    [[nodiscard]] float maxValue() const noexcept { return Max; }
    void setValue(float Value);
    [[nodiscard]] float value() const noexcept { return Value; }

    // 步长; 0 = 连续.
    void setStep(float Value);
    [[nodiscard]] float step() const noexcept { return Step; }

    // 方向.
    void setVertical(bool Value);
    [[nodiscard]] bool isVertical() const noexcept { return Vertical; }

    // 是否显示当前值(占位: 文本随控件接入).
    void setShowValue(bool Value) noexcept { ShowValue = Value; }
    [[nodiscard]] bool isShowValue() const noexcept { return ShowValue; }

    // true: 拖动中连续触发 on-change; false: 释放时才触发.
    void setContinuous(bool Value) noexcept { Continuous = Value; }
    [[nodiscard]] bool isContinuous() const noexcept { return Continuous; }

    // 事件.
    ChangeCallback& change() noexcept { return Change; }
    CommitCallback& commit() noexcept { return Commit; }

    // 轨道/拇指尺寸.
    void setTrackThickness(float Value);
    void setThumbSize(float Value);
    [[nodiscard]] float thumbSize() const noexcept { return ThumbSize; }

    // 固有尺寸.
    void setPreferredSize(Vec2f Value);
    [[nodiscard]] Vec2f preferredSize() const noexcept { return PreferredSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    void describe(AccessibilityNode& Node) const override;

    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerMoved(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerUp(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeydown(UIKeyEvent const& Event) override;
    void onFocusGained() override;
    void onFocusLost() override;

private:
    // 局部坐标 → 值.
    [[nodiscard]] float valueFromPoint(Point Local) const;
    void setValueInternal(float Value, bool FromDrag);
    // 步进取整.
    [[nodiscard]] float snapToStep(float Value) const;

    float Min{0};
    float Max{100};
    float Value{50};
    float Step{1};
    bool Vertical{false};
    bool ShowValue{true};
    bool Continuous{false};
    float TrackThickness{6.0f};
    float ThumbSize{20.0f};
    Vec2f PreferredSize{160, 20};
    bool Dragging{false};
    bool CommitPending{false};
    ChangeCallback Change;
    CommitCallback Commit;
};

} // namespace caelum::ui
