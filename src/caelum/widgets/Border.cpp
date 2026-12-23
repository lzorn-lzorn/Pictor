// Border.cpp — 边框容器实现(圆角描边 + 背景 + 内容内边距).

#include <caelum/widgets/Border.hpp>

#include <caelum/PaintContext.hpp>

#include <algorithm>

namespace caelum::ui {

void Border::setBorderWidth(float Value)
{
    Value = std::max(0.0f, Value);
    if (BorderWidth == Value)
    {
        return;
    }
    BorderWidth = Value;
    invalidate(EInvalidationReason::IVisual);
}

void Border::setBorderColor(Color Value)
{
    if (BorderColor == Value)
    {
        return;
    }
    BorderColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void Border::setCornerRadius(float Value)
{
    Value = std::max(0.0f, Value);
    if (CornerRadius == Value)
    {
        return;
    }
    CornerRadius = Value;
    invalidate(EInvalidationReason::Paint);
}

void Border::setBackgroundColor(Color Value)
{
    if (BackgroundColor == Value)
    {
        return;
    }
    BackgroundColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void Border::setPadding(EdgeInsets Value)
{
    if (Padding == Value)
    {
        return;
    }
    Padding = Value;
    invalidate(EInvalidationReason::IVisual);
}

Vec2f Border::onMeasure(MeasureConstraints Constraints) const
{
    Vec2f Desired{};
    if (Widget const* Child = child())
    {
        Desired = Child->measure(Constraints);
    }
    float const Inset = BorderWidth + Padding.horizontal();
    float const InsetY = BorderWidth + Padding.vertical();
    return {Desired.x() + Inset, Desired.y() + InsetY};
}

void Border::onArrange(Rect LocalContent)
{
    if (LeafSlot* Slot = childSlot())
    {
        Slot->setPadding({Padding.L + BorderWidth, Padding.T + BorderWidth,
                          Padding.R + BorderWidth, Padding.B + BorderWidth});
        Slot->setLayoutEnabled(true);
    }
    (void)LocalContent;
}

void Border::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    if (BackgroundColor.a() > 0)
    {
        Context.fillRoundedRect({0, 0, B.W, B.H}, CornerRadius, BackgroundColor);
    }
    if (BorderWidth > 0)
    {
        Context.strokeRoundedRect({0, 0, B.W, B.H}, CornerRadius, BorderColor, BorderWidth);
    }
}

} // namespace caelum::ui
