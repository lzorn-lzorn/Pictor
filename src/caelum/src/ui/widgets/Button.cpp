// Button.cpp — 参考实现 ButtonWidget.cpp 的收编 + 状态位升级.

#include <caelum/ui/widgets/Button.hpp>

#include <caelum/ui/PaintContext.hpp>

#include <caelum/Core/Error.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace caelum::ui {

namespace {

Vec2f GetPaddingSize(Padding Insets)
{
    return {Insets.L + Insets.R, Insets.T + Insets.B};
}

Vec2f SubtractPadding(Vec2f Size, Padding Insets)
{
    const Vec2f Total = GetPaddingSize(Insets);
    return {std::max(0.0f, Size.X - Total.X), std::max(0.0f, Size.Y - Total.Y)};
}

void ValidateNonNegative(float Value, char const* Name)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        ThrowInvalidArgument(std::string(Name) + " must be finite and nonnegative");
    }
}

bool IsActivationKey(UiKeyEvent const& Event)
{
    return Event.Key == EKey::Space || Event.Key == EKey::Return;
}

} // namespace

Button::Button()
{
    SetAcceptEvents(true);
    SetFocusable(true);
}

Button::Button(std::unique_ptr<Widget> Content) : Button()
{
    SetChild(std::move(Content));
}

void Button::SetBackgroundColor(Color Value)
{
    BackgroundColor_ = Value;
    InvalidateVisual();
}

void Button::SetHoverColor(Color Value)
{
    HoverColor_ = Value;
    InvalidateVisual();
}

void Button::SetPressedColor(Color Value)
{
    PressedColor_ = Value;
    InvalidateVisual();
}

void Button::SetDisabledColor(Color Value)
{
    DisabledColor_ = Value;
    InvalidateVisual();
}

void Button::SetBorderThickness(float Value)
{
    ValidateNonNegative(Value, "BorderThickness");
    BorderThickness_ = Value;
    InvalidateVisual();
}

void Button::SetCornerRadius(float Value)
{
    ValidateNonNegative(Value, "CornerRadius");
    CornerRadius_ = Value;
    InvalidateVisual();
}

void Button::SetPadding(Padding Value)
{
    PaddingValue_ = Value;
    if (auto* Slot = GetChildSlot())
    {
        Slot->SetPadding(Value);
    }
}

void Button::SetEnabled(bool Value)
{
    if (IsEnabled() == Value)
    {
        return;
    }
    Widget::SetEnabled(Value);
    if (!Value)
    {
        // 用状态位助手复位, 使 Hover/Pressed 变化回调保持同步.
        SetPressed(false);
        KeyPressed_ = false;
    }
    InvalidateVisual();
}

Vec2f Button::OnMeasure(MeasureConstraints Constraints) const
{
    const Vec2f Inner = SubtractPadding({Constraints.MaxW, Constraints.MaxH}, PaddingValue_);
    Vec2f Desired{};
    if (Widget const* Child = GetChild())
    {
        Desired = Child->Measure({0, Inner.X, 0, Inner.Y});
    }
    return Desired + GetPaddingSize(PaddingValue_);
}

void Button::OnArrange(Rect)
{
    SyncChildSlot();
}

void Button::OnPaint(PaintContext& Context) const
{
    const Rect R{0, 0, GetBounds().W, GetBounds().H};
    Context.FillRoundedRect(R, CornerRadius_, GetEffectiveFillColor());
    if (BorderThickness_ > 0)
    {
        Context.StrokeRoundedRect(R, CornerRadius_, BorderColor_, BorderThickness_);
    }
}

void Button::OnStateChanged(EWidgetState OldState, EWidgetState NewState)
{
    Widget::OnStateChanged(OldState, NewState);
    const bool Hovered = HasState(NewState, EWidgetState::Hovered);
    const bool Pressed = HasState(NewState, EWidgetState::Pressed);
    const bool OldHovered = HasState(OldState, EWidgetState::Hovered);
    const bool OldPressed = HasState(OldState, EWidgetState::Pressed);
    if (Hovered != OldHovered && !OnHoverChanged_.Empty())
    {
        OnHoverChanged_(Hovered);
    }
    if (Pressed != OldPressed && !OnPressedChanged_.Empty())
    {
        OnPressedChanged_(Pressed);
    }
}

EventReply Button::OnPointerDown(UiPointerEvent const& Event, Point)
{
    if (!IsEffectivelyEnabled() || Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    SetPressed(true);
    if (!OnDown_.Empty())
    {
        OnDown_();
    }
    return EventReplyHandled;
}

EventReply Button::OnPointerUp(UiPointerEvent const& Event, Point)
{
    if (Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    SetPressed(false);
    if (!IsEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    if (!OnUp_.Empty())
    {
        OnUp_();
    }
    return EventReplyHandled;
}

EventReply Button::OnPointerClicked(UiPointerEvent const& Event, Point)
{
    if (!IsEffectivelyEnabled() || Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    FireClick();
    return EventReplyHandled;
}

EventReply Button::OnPointerEnter(UiPointerEvent const&, Point)
{
    // 悬停状态位由路由层维护(§2.1); 此处仅处理视觉与回调经 OnStateChanged 触发.
    return IsEffectivelyEnabled() ? EventReplyHandled : EventReplyUnhandled;
}

EventReply Button::OnPointerLeave(UiPointerEvent const&, Point)
{
    // 指针移出时取消按下视觉, 避免拖出后释放导致状态滞留(参考语义).
    SetPressed(false);
    return IsEffectivelyEnabled() ? EventReplyHandled : EventReplyUnhandled;
}

EventReply Button::OnKeyDown(UiKeyEvent const& Event)
{
    if (!IsEffectivelyEnabled() || !IsActivationKey(Event))
    {
        return EventReplyUnhandled;
    }
    if (Event.Repeat)
    {
        return EventReplyHandled;
    }
    KeyPressed_ = true;
    SetPressed(true);
    return EventReplyHandled;
}

EventReply Button::OnKeyUp(UiKeyEvent const& Event)
{
    if (!IsActivationKey(Event))
    {
        return EventReplyUnhandled;
    }
    const bool WasPressed = KeyPressed_;
    KeyPressed_ = false;
    SetPressed(false);
    if (IsEffectivelyEnabled() && WasPressed)
    {
        FireClick();
        return EventReplyHandled;
    }
    return EventReplyUnhandled;
}

void Button::OnFocusLost()
{
    SetPressed(false);   // §5.4 兼容: 失焦复位按压态
}

Color Button::GetEffectiveFillColor() const noexcept
{
    if (!IsEffectivelyEnabled())
    {
        return DisabledColor_;
    }
    if (IsPressed())
    {
        return PressedColor_;
    }
    if (IsHovered())
    {
        return HoverColor_;
    }
    return BackgroundColor_;
}

void Button::SetPressed(bool Value)
{
    SetStateBits(EWidgetState::Pressed, Value);
}

void Button::FireClick()
{
    if (!OnClick_.Empty())
    {
        OnClick_();
    }
}

void Button::SyncChildSlot()
{
    if (auto* Slot = GetChildSlot())
    {
        if (!Slot->IsLayoutEnabled())
        {
            Slot->SetLayoutEnabled(true);
        }
        const Padding Current = Slot->GetPadding();
        if (Current.L != PaddingValue_.L || Current.T != PaddingValue_.T ||
            Current.R != PaddingValue_.R || Current.B != PaddingValue_.B)
        {
            Slot->SetPadding(PaddingValue_);
        }
    }
}

} // namespace caelum::ui
