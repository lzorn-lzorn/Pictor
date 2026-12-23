// SizeBox.cpp — 尺寸框实现(约束收紧 + 单子排布).

#include <caelum/widgets/SizeBox.hpp>

#include <algorithm>

namespace caelum::ui {

void SizeBox::setWidth(float Value)
{
    Value = std::max(0.0f, Value);
    if (Width == Value)
    {
        return;
    }
    Width = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SizeBox::setHeight(float Value)
{
    Value = std::max(0.0f, Value);
    if (Height == Value)
    {
        return;
    }
    Height = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SizeBox::setMinWidth(float Value)
{
    Value = std::max(0.0f, Value);
    if (MinWidth == Value)
    {
        return;
    }
    MinWidth = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SizeBox::setMinHeight(float Value)
{
    Value = std::max(0.0f, Value);
    if (MinHeight == Value)
    {
        return;
    }
    MinHeight = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SizeBox::setMaxWidth(float Value)
{
    Value = std::max(0.0f, Value);
    if (MaxWidth == Value)
    {
        return;
    }
    MaxWidth = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SizeBox::setMaxHeight(float Value)
{
    Value = std::max(0.0f, Value);
    if (MaxHeight == Value)
    {
        return;
    }
    MaxHeight = Value;
    invalidate(EInvalidationReason::IVisual);
}

Vec2f SizeBox::onMeasure(MeasureConstraints Constraints) const
{
    // 约束收紧: 固定/最小/最大合并进子测量约束.
    MeasureConstraints Inner = Constraints;
    if (Width > 0)
    {
        Inner.MinW = Inner.MaxW = Width;
    }
    else
    {
        Inner.MinW = std::max(Inner.MinW, MinWidth);
        if (MaxWidth > 0)
        {
            Inner.MaxW = std::min(Inner.MaxW, MaxWidth);
        }
    }
    if (Height > 0)
    {
        Inner.MinH = Inner.MaxH = Height;
    }
    else
    {
        Inner.MinH = std::max(Inner.MinH, MinHeight);
        if (MaxHeight > 0)
        {
            Inner.MaxH = std::min(Inner.MaxH, MaxHeight);
        }
    }
    Vec2f Desired{};
    if (Widget const* Child = child())
    {
        Desired = Child->measure(Inner);
    }
    // 自身尺寸承诺: 固定值优先, 其次子测量 + 最小钳制.
    float const OutW = Width > 0 ? Width : std::max(MinWidth, Desired.x());
    float const OutH = Height > 0 ? Height : std::max(MinHeight, Desired.y());
    return {OutW, OutH};
}

} // namespace caelum::ui
