// Checkbox.hpp — 复选框(规格 Checkbox): 三态勾选 + 标签文字.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/widgets/Widget.hpp>

#include <string>

namespace caelum::ui {

class PICTOR_CORE_API Checkbox : public LeafWidget {
public:
    using ChangeCallback = Delegate<void(bool)>;

    Checkbox();

    // 是否勾选(下次点击从半选回到未选).
    void setChecked(bool Value);
    [[nodiscard]] bool isChecked() const noexcept { return Checked; }

    // 半选(仅展示态; 下次点击回到未选).
    void setIndeterminate(bool Value);
    [[nodiscard]] bool isIndeterminate() const noexcept { return Indeterminate; }

    // 显示文字.
    void setLabel(std::string Value);
    [[nodiscard]] std::string const& label() const noexcept { return Label; }

    // 勾选变化事件.
    ChangeCallback& change() noexcept { return Change; }

    // 视觉尺寸.
    void setBoxSize(float Value);
    [[nodiscard]] float boxSize() const noexcept { return BoxSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    void onStateChanged(EWidgetState OldState, EWidgetState NewState) override;
    void describe(AccessibilityNode& Node) const override;

    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeyup(UIKeyEvent const& Event) override;

private:
    void toggle();
    bool Checked{false};
    bool Indeterminate{false};
    std::string Label;
    float BoxSize{20.0f};
    ChangeCallback Change;
};

} // namespace caelum::ui
