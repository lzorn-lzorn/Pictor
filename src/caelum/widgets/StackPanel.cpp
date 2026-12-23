// StackPanel.cpp — 覆盖层面板实现(自由偏移层叠).

#include <caelum/widgets/StackPanel.hpp>

namespace caelum::ui {

StackSlot::StackSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

void StackSlot::setOffset(Vec2f Value)
{
    if (Offset == Value)
    {
        return;
    }
    Offset = Value;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void StackSlot::setPivot(Vec2f Value)
{
    if (Pivot == Value)
    {
        return;
    }
    Pivot = Value;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void StackSlot::setZOrder(int32_t Value) noexcept
{
    if (ZOrder == Value)
    {
        return;
    }
    ZOrder = Value;
    parent()->invalidate(EInvalidationReason::ChildOrder);
}

int StackSlot::zOrder() const noexcept
{
    return ZOrder;
}

std::unique_ptr<PanelSlot> StackPanel::createSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<StackSlot>(*this, std::move(Child));
}

StackSlot& StackPanel::addChildToStack(std::unique_ptr<Widget> Child)
{
    return static_cast<StackSlot&>(addSlot(std::move(Child)));
}

void StackPanel::arrangeChildren(Rect Content)
{
    for (size_t I = 0; I < slotCount(); ++I)
    {
        auto* Slot = dynamic_cast<StackSlot*>(&slot(I));
        if (!Slot || !Slot->child())
        {
            continue;
        }
        Vec2f const Size = Slot->child()->measure({0, Content.W, 0, Content.H});
        Rect const Target{
            Content.X + Slot->offset().x() - Size.x() * Slot->pivot().x(),
            Content.Y + Slot->offset().y() - Size.y() * Slot->pivot().y(),
            Size.x(), Size.y(),
        };
        Slot->arrange(Target);
    }
}

} // namespace caelum::ui
