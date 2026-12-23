#include <caelum/widgets/FlexibleBox.hpp>

#include <caelum/Error.hpp>

#include <cmath>
#include <utility>

namespace caelum::ui {

FlexibleBox::FlexibleBox(EFlexDirection Direction)
{
    Layout.Direction = Direction;
}

std::unique_ptr<PanelSlot> FlexibleBox::createSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<FlexibleSlot>(*this, std::move(Child));
}

void FlexibleBox::setDirection(EFlexDirection Value) noexcept
{
    Layout.Direction = Value;
    invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::setMainAxisAlignment(EMainAxisAlignment Value) noexcept
{
    Layout.MainAxisAlignment = Value;
    invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::setCrossAxisAlignment(ECrossAxisAlignment Value) noexcept
{
    Layout.CrossAxisAlignment = Value;
    invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::setSpacing(float Value)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        throwInvalidArgument("Flex spacing must be finite and nonnegative");
    }
    Layout.Spacing = Value;
    invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::setOverflow(EFlexOverflow Value) noexcept
{
    Layout.Overflow = Value;
    invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::setWrap(bool Value) noexcept
{
    if (Wrap == Value)
    {
        return;
    }
    Wrap = Value;
    invalidate(EInvalidationReason::IVisual);
}

FlexibleSlot& FlexibleBox::addChild(std::unique_ptr<Widget> Child)
{
    return static_cast<FlexibleSlot&>(PanelWidget::addSlot(std::move(Child)));
}

FlexibleSlot& FlexibleBox::childSlot(size_t Index)
{
    return static_cast<FlexibleSlot&>(PanelWidget::childSlot(Index));
}

FlexibleSlot const& FlexibleBox::childSlot(size_t Index) const
{
    return static_cast<FlexibleSlot const&>(PanelWidget::childSlot(Index));
}

Vec2f FlexibleBox::onMeasure(MeasureConstraints Constraints) const
{
    measureSlots.clear();
    measureSlots.reserve(slotCount());
    for (size_t Index = 0; Index < slotCount(); ++Index)
    {
        measureSlots.push_back(&static_cast<FlexibleSlot const&>(slot(Index)));
    }
    return Layout.measure(measureSlots, Constraints);
}

void FlexibleBox::arrangeChildren(Rect Content)
{
    arrangeSlots.clear();
    arrangeSlots.reserve(slotCount());
    for (size_t Index = 0; Index < slotCount(); ++Index)
    {
        arrangeSlots.push_back(&static_cast<FlexibleSlot&>(slot(Index)));
    }
    Layout.arrange(arrangeSlots, Content);
}

} // namespace caelum::ui
