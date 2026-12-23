// Slider.cpp — 滑块实现(轨道 + 填充 + 拇指; 拖动捕获 + 键盘步进).

#include <caelum/widgets/Slider.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

Slider::Slider()
{
    setAcceptEvents(true);
    setFocusable(true);
}

void Slider::setRange(float MinValue, float MaxValue)
{
    if (!std::isfinite(MinValue) || !std::isfinite(MaxValue) || MinValue >= MaxValue)
    {
        return;
    }
    Min = MinValue;
    Max = MaxValue;
    Value = std::clamp(Value, Min, Max);
    invalidate(EInvalidationReason::Paint);
}

void Slider::setValue(float NewValue)
{
    setValueInternal(snapToStep(std::clamp(NewValue, Min, Max)), false);
}

void Slider::setStep(float ValueStep)
{
    if (!std::isfinite(ValueStep) || ValueStep < 0)
    {
        return;
    }
    Step = ValueStep;
    Value = snapToStep(Value);
    invalidate(EInvalidationReason::Paint);
}

void Slider::setVertical(bool ValueFlag)
{
    if (Vertical == ValueFlag)
    {
        return;
    }
    Vertical = ValueFlag;
    invalidate(EInvalidationReason::IVisual);
}

void Slider::setTrackThickness(float ValueFlag)
{
    TrackThickness = std::max(1.0f, ValueFlag);
    invalidate(EInvalidationReason::Paint);
}

void Slider::setThumbSize(float ValueFlag)
{
    ThumbSize = std::max(4.0f, ValueFlag);
    invalidate(EInvalidationReason::Paint);
}

void Slider::setPreferredSize(Vec2f ValueFlag)
{
    if (PreferredSize == ValueFlag)
    {
        return;
    }
    PreferredSize = ValueFlag;
    invalidate(EInvalidationReason::IVisual);
}

float Slider::snapToStep(float InValue) const
{
    if (Step <= 0 || Max <= Min)
    {
        return InValue;
    }
    return Min + std::round((InValue - Min) / Step) * Step;
}

float Slider::valueFromPoint(Point Local) const
{
    Rect const B = bounds();
    float const Fraction = Vertical
        ? (B.H > 0 ? 1.0f - std::clamp(Local.y() / B.H, 0.0f, 1.0f) : 0.0f)
        : (B.W > 0 ? std::clamp(Local.x() / B.W, 0.0f, 1.0f) : 0.0f);
    return Min + Fraction * (Max - Min);
}

void Slider::setValueInternal(float NewValue, bool FromDrag)
{
    NewValue = snapToStep(std::clamp(NewValue, Min, Max));
    if (Value == NewValue && !FromDrag)
    {
        return;
    }
    bool const Changed = Value != NewValue;
    Value = NewValue;
    invalidate(EInvalidationReason::Paint);
    if (!Changed)
    {
        return;
    }
    if (!FromDrag || Continuous)
    {
        if (!Change.isEmpty())
        {
            Change(Value);
        }
        invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    }
    else
    {
        CommitPending = true;
    }
}

Vec2f Slider::onMeasure(MeasureConstraints) const
{
    return Vertical ? Vec2f{std::max(PreferredSize.y(), ThumbSize), PreferredSize.x()}
                    : PreferredSize;
}

void Slider::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    Color const TrackColor{0.16f, 0.16f, 0.16f, 1};
    Color const FillColor{0.25f, 0.63f, 1.0f, 1};
    Color const ThumbColor{1, 1, 1, 1};
    float const Fraction = (Max > Min) ? std::clamp((Value - Min) / (Max - Min), 0.0f, 1.0f) : 0.0f;
    if (Vertical)
    {
        float const TrackX = (B.W - TrackThickness) * 0.5f;
        Context.fillRoundedRect({TrackX, 0, TrackThickness, B.H}, TrackThickness * 0.5f, TrackColor);
        float const FillH = std::max(0.0f, (B.H - ThumbSize) * Fraction + ThumbSize * 0.5f);
        Context.fillRoundedRect({TrackX, B.H - FillH, TrackThickness, FillH},
                                TrackThickness * 0.5f, FillColor);
        float const ThumbY = std::clamp((B.H - ThumbSize) * (1.0f - Fraction), 0.0f, std::max(0.0f, B.H - ThumbSize));
        Context.fillCircle({B.W * 0.5f, ThumbY + ThumbSize * 0.5f}, ThumbSize * 0.5f, ThumbColor);
    }
    else
    {
        float const TrackY = (B.H - TrackThickness) * 0.5f;
        Context.fillRoundedRect({0, TrackY, B.W, TrackThickness}, TrackThickness * 0.5f, TrackColor);
        float const FillW = std::max(0.0f, (B.W - ThumbSize) * Fraction + ThumbSize * 0.5f);
        Context.fillRoundedRect({0, TrackY, FillW, TrackThickness}, TrackThickness * 0.5f, FillColor);
        float const ThumbX = std::clamp((B.W - ThumbSize) * Fraction, 0.0f, std::max(0.0f, B.W - ThumbSize));
        Context.fillCircle({ThumbX + ThumbSize * 0.5f, B.H * 0.5f}, ThumbSize * 0.5f, ThumbColor);
    }
}

void Slider::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::Slider;
    Node.Value = std::to_string(Value);
}

EventReply Slider::onPointerDown(UIPointerEvent const&, Point LocalPoint)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    Dragging = true;
    setValueInternal(valueFromPoint(LocalPoint), true);
    return EventReplyHandled;
}

EventReply Slider::onPointerMoved(UIPointerEvent const&, Point LocalPoint)
{
    if (!Dragging)
    {
        return EventReplyUnhandled;
    }
    setValueInternal(valueFromPoint(LocalPoint), true);
    return EventReplyHandled;
}

EventReply Slider::onPointerUp(UIPointerEvent const&, Point)
{
    if (!Dragging)
    {
        return EventReplyUnhandled;
    }
    Dragging = false;
    if (CommitPending || !Continuous)
    {
        CommitPending = false;
        if (!Commit.isEmpty())
        {
            Commit(Value);
        }
        invokeWidgetHandler(*this, EWidgetEvent::Commit, Point{});
        if (!Continuous && !Change.isEmpty())
        {
            Change(Value);
        }
        if (!Continuous)
        {
            invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
        }
    }
    return EventReplyHandled;
}

EventReply Slider::onkeydown(UIKeyEvent const& Event)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    float const Increment = Step > 0 ? Step : (Max - Min) * 0.01f;
    float Delta = 0;
    switch (Event.Key)
    {
        case EKey::Left: case EKey::Down: Delta = -Increment; break;
        case EKey::Right: case EKey::Up: Delta = Increment; break;
        case EKey::Home: setValue(Min); return EventReplyHandled;
        case EKey::End: setValue(Max); return EventReplyHandled;
        default: return EventReplyUnhandled;
    }
    setValue(Value + Delta);
    return EventReplyHandled;
}

void Slider::onFocusGained()
{
    invalidate(EInvalidationReason::Paint);
}

void Slider::onFocusLost()
{
    Dragging = false;
    invalidate(EInvalidationReason::Paint);
}

} // namespace caelum::ui
