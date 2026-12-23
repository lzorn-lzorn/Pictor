// Checkbox.cpp — 复选框实现(方框 + 勾号/半选 + 标签).

#include <caelum/widgets/Checkbox.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>

namespace caelum::ui {

Checkbox::Checkbox()
{
    setAcceptEvents(true);
    setFocusable(true);
}

void Checkbox::setChecked(bool Value)
{
    if (Checked == Value)
    {
        return;
    }
    Checked = Value;
    if (Value)
    {
        Indeterminate = false;
    }
    setStateBits(EWidgetState::Checked, Value);
    invalidate(EInvalidationReason::Paint);
}

void Checkbox::setIndeterminate(bool Value)
{
    if (Indeterminate == Value)
    {
        return;
    }
    Indeterminate = Value;
    if (Value)
    {
        Checked = false;
        setStateBits(EWidgetState::Checked, false);
    }
    invalidate(EInvalidationReason::Paint);
}

void Checkbox::setLabel(std::string Value)
{
    if (Label == Value)
    {
        return;
    }
    Label = std::move(Value);
    invalidate(EInvalidationReason::IVisual);
}

void Checkbox::setBoxSize(float Value)
{
    if (BoxSize == Value)
    {
        return;
    }
    BoxSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void Checkbox::toggle()
{
    if (Indeterminate)
    {
        Indeterminate = false;
        Checked = false;
    }
    else
    {
        Checked = !Checked;
    }
    setStateBits(EWidgetState::Checked, Checked);
    if (!Change.isEmpty())
    {
        Change(Checked);
    }
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    invalidate(EInvalidationReason::Paint);
}

Vec2f Checkbox::onMeasure(MeasureConstraints Constraints) const
{
    (void)Constraints;
    Vec2f Out{BoxSize, BoxSize};
    if (!Label.empty())
    {
        // 标签文字经文字排版引擎测量(复用 FontService 默认字体).
        auto Engine = FontService::self().createTextLayoutEngine();
        Engine->setText(Label);
        Out = {BoxSize + 8.0f + Engine->measure().x(), std::max(BoxSize, Engine->measure().y())};
    }
    return Out;
}

void Checkbox::onPaint(PaintContext& Context) const
{
    // 方框.
    Rect const Box{0, 0, BoxSize, BoxSize};
    float const Radius = std::min(BoxSize, 6.0f);
    Color const FrameColor = isEffectivelyEnabled() ? Color{1, 1, 1, 1} : Color{0.5f, 0.5f, 0.5f, 1};
    Context.fillRoundedRect(Box, Radius, {0.15f, 0.15f, 0.2f, 1});
    Context.strokeRoundedRect(Box, Radius, FrameColor, 1.5f);
    // 勾号/半选.
    if (Checked)
    {
        Point const Check[] = {
            {BoxSize * 0.22f, BoxSize * 0.55f},
            {BoxSize * 0.42f, BoxSize * 0.75f},
            {BoxSize * 0.8f, BoxSize * 0.28f},
        };
        Context.strokePath(Check, {0.35f, 0.85f, 0.5f, 1}, 2.5f, false);
    }
    else if (Indeterminate)
    {
        Context.fillRect({BoxSize * 0.22f, BoxSize * 0.44f, BoxSize * 0.56f, BoxSize * 0.12f},
                         {0.35f, 0.85f, 0.5f, 1});
    }
    // 标签.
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

void Checkbox::onStateChanged(EWidgetState, EWidgetState)
{
    invalidate(EInvalidationReason::Paint);
}

void Checkbox::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::CheckBox;
    Node.Name = Label;
    if (Checked)
    {
        Node.States.push_back(EAccessibilityState::Checked);
    }
}

EventReply Checkbox::onPointerClicked(UIPointerEvent const&, Point)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    toggle();
    return EventReplyHandled;
}

EventReply Checkbox::onkeyup(UIKeyEvent const& Event)
{
    if (Event.Key != EKey::Space || !isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    toggle();
    return EventReplyHandled;
}

} // namespace caelum::ui
