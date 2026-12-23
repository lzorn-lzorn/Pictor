// RadioButton.hpp — 单选框(规格 RadioButton): 同组互斥 + 标签.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/widgets/Widget.hpp>

#include <string>

namespace caelum::ui {

class PICTOR_CORE_API RadioButton : public LeafWidget {
public:
    using ChangeCallback = Delegate<void(bool)>;

    RadioButton();

    // 组名(同组互斥; 自由字符串).
    void setGroup(std::string Value);
    [[nodiscard]] std::string const& group() const noexcept { return Group; }

    // 该单选框的值(自由字符串, 可重复).
    void setValue(std::string Value);
    [[nodiscard]] std::string const& value() const noexcept { return ValueText; }

    // 初始是否选中(选中时同组其余取消).
    void setChecked(bool Value);
    [[nodiscard]] bool isChecked() const noexcept { return Checked; }

    // 显示文字.
    void setLabel(std::string Value);
    [[nodiscard]] std::string const& label() const noexcept { return Label; }

    // 选中变化事件(参数 = 是否选中).
    ChangeCallback& change() noexcept { return Change; }

    void setBoxSize(float Value);
    [[nodiscard]] float boxSize() const noexcept { return BoxSize; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onPaint(PaintContext& Context) const override;
    void describe(AccessibilityNode& Node) const override;

    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeyup(UIKeyEvent const& Event) override;

private:
    // 选中自身并解除同组其余(点击/键盘共用入口).
    void select();

private:
    std::string Group;
    std::string ValueText;
    bool Checked{false};
    std::string Label;
    float BoxSize{20.0f};
    ChangeCallback Change;
};

// 同组互斥: 点选后同组其余单选取消(经父链收集同 group 的 RadioButton).
void uncheckRadioGroup(Widget const& Scope, std::string_view Group, RadioButton const* Keep);

} // namespace caelum::ui
