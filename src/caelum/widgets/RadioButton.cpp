// RadioButton.cpp — 单选框实现(圆点 + 标签 + 同组互斥).

#include <caelum/widgets/RadioButton.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>

namespace caelum::ui {

RadioButton::RadioButton()
{
    setAcceptEvents(true);
    setFocusable(true);
}

void RadioButton::setGroup(std::string Value)
{
    Group = std::move(Value);
}

void RadioButton::setValue(std::string Value)
{
    ValueText = std::move(Value);
}

void RadioButton::setChecked(bool Value)
{
    if (Checked == Value)
    {
        return;
    }
    Checked = Value;
    setStateBits(EWidgetState::Checked, Value);
    if (!Change.isEmpty())
    {
        Change(Value);
    }
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    invalidate(EInvalidationReason::Paint);
}

void RadioButton::setLabel(std::string Value)
{
    if (Label == Value)
    {
        return;
    }
    Label = std::move(Value);
    invalidate(EInvalidationReason::IVisual);
}

void RadioButton::setBoxSize(float Value)
{
    if (BoxSize == Value)
    {
        return;
    }
    BoxSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

Vec2f RadioButton::onMeasure(MeasureConstraints Constraints) const
{
    (void)Constraints;
    Vec2f Out{BoxSize, BoxSize};
    if (!Label.empty())
    {
        auto Engine = FontService::self().createTextLayoutEngine();
        Engine->setText(Label);
        Out = {BoxSize + 8.0f + Engine->measure().x(), std::max(BoxSize, Engine->measure().y())};
    }
    return Out;
}

void RadioButton::onPaint(PaintContext& Context) const
{
    Color const FrameColor = isEffectivelyEnabled() ? Color{1, 1, 1, 1} : Color{0.5f, 0.5f, 0.5f, 1};
    Point const Center{BoxSize * 0.5f, BoxSize * 0.5f};
    Context.fillCircle(Center, BoxSize * 0.5f, {0.15f, 0.15f, 0.2f, 1});
    Context.strokeCircle(Center, BoxSize * 0.5f, FrameColor, 1.5f);
    if (Checked)
    {
        Context.fillCircle(Center, BoxSize * 0.26f, {0.35f, 0.85f, 0.5f, 1});
    }
    if (!Label.empty())
    {
        auto Engine = FontService::self().createTextLayoutEngine();
        Engine->setText(Label);
        Engine->setMaxWidth(std::max(0.0f, bounds().W - BoxSize - 8.0f));
        Context.pushTransform(Transform{1, 0, 0, 1, BoxSize + 8.0f, 0.0f});
        Engine->paint(Context);
        Context.popTransform();
    }
}

void RadioButton::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::Unknown;   // 单选框暂无专用角色(映射 CheckBox 语义).
    Node.Name = Label;
    if (Checked)
    {
        Node.States.push_back(EAccessibilityState::Checked);
    }
}

EventReply RadioButton::onPointerClicked(UIPointerEvent const&, Point)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    select();
    return EventReplyHandled;
}

void RadioButton::select()
{
    setChecked(true);
    // 同组互斥: 从根收集同 group 的其余按钮并取消.
    Widget const* Root = this;
    while (Root->parent())
    {
        Root = Root->parent();
    }
    uncheckRadioGroup(*Root, Group, this);
}

EventReply RadioButton::onkeyup(UIKeyEvent const& Event)
{
    if (Event.Key != EKey::Space || !isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    select();
    return EventReplyHandled;
}

void uncheckRadioGroup(Widget const& Scope, std::string_view Group, RadioButton const* Keep)
{
    auto Visit = [&](auto&& Self, Widget const& W) -> void {
        if (auto* Radio = dynamic_cast<RadioButton const*>(&W))
        {
            if (Radio != Keep && Radio->group() == Group && Radio->isChecked())
            {
                const_cast<RadioButton*>(Radio)->setChecked(false);
            }
        }
        for (size_t I = 0; I < W.getChildCount(); ++I)
        {
            if (Widget const* Child = W.getChildAt(I))
            {
                Self(Self, *Child);
            }
        }
    };
    Visit(Visit, Scope);
}

} // namespace caelum::ui
