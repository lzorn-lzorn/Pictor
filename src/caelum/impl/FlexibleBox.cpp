#include <caelum/FlexibleBox.hpp>

#include <caelum/Error.hpp>

#include <cmath>
#include <utility>

namespace caelum::ui {

FlexibleBox::FlexibleBox(EFlexDirection Direction)
{
    Layout_.Direction = Direction;
}

std::unique_ptr<PanelSlot> FlexibleBox::CreateSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<FlexibleSlot>(*this, std::move(Child));
}

void FlexibleBox::SetDirection(EFlexDirection Value) noexcept
{
    Layout_.Direction = Value;
    Invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::SetMainAxisAlignment(EMainAxisAlignment Value) noexcept
{
    Layout_.MainAxisAlignment = Value;
    Invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::SetCrossAxisAlignment(ECrossAxisAlignment Value) noexcept
{
    Layout_.CrossAxisAlignment = Value;
    Invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::SetSpacing(float Value)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        ThrowInvalidArgument("Flex spacing must be finite and nonnegative");
    }
    Layout_.Spacing = Value;
    Invalidate(EInvalidationReason::IVisual);
}

void FlexibleBox::SetOverflow(EFlexOverflow Value) noexcept
{
    Layout_.Overflow = Value;
    Invalidate(EInvalidationReason::IVisual);
}

FlexibleSlot& FlexibleBox::AddChild(std::unique_ptr<Widget> Child)
{
    return static_cast<FlexibleSlot&>(PanelWidget::AddSlot(std::move(Child)));
}

FlexibleSlot& FlexibleBox::GetChildSlot(std::size_t Index)
{
    return static_cast<FlexibleSlot&>(PanelWidget::GetChildSlot(Index));
}

FlexibleSlot const& FlexibleBox::GetChildSlot(std::size_t Index) const
{
    return static_cast<FlexibleSlot const&>(PanelWidget::GetChildSlot(Index));
}

Vec2f FlexibleBox::OnMeasure(MeasureConstraints Constraints) const
{
    MeasureSlots_.clear();
    MeasureSlots_.reserve(GetSlotCount());
    for (std::size_t Index = 0; Index < GetSlotCount(); ++Index)
    {
        MeasureSlots_.push_back(&static_cast<FlexibleSlot const&>(GetSlot(Index)));
    }
    return Layout_.Measure(MeasureSlots_, Constraints);
}

void FlexibleBox::ArrangeChildren(Rect Content)
{
    ArrangeSlots_.clear();
    ArrangeSlots_.reserve(GetSlotCount());
    for (std::size_t Index = 0; Index < GetSlotCount(); ++Index)
    {
        ArrangeSlots_.push_back(&static_cast<FlexibleSlot&>(GetSlot(Index)));
    }
    Layout_.Arrange(ArrangeSlots_, Content);
}

} // namespace caelum::ui
