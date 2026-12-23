// SafeZone.cpp — 安全区实现(内边距并入 LeafSlot).

#include <caelum/widgets/SafeZone.hpp>

#include <algorithm>

namespace caelum::ui {

void SafeZone::setInsets(EdgeInsets Value)
{
    if (Insets == Value)
    {
        return;
    }
    Insets = Value;
    invalidate(EInvalidationReason::IVisual);
}

void SafeZone::onArrange(Rect LocalContent)
{
    if (LeafSlot* Slot = childSlot())
    {
        // 平台安全区(桌面恒零)并入显式 insets.
        Slot->setPadding(Insets);
        Slot->setLayoutEnabled(true);
    }
    (void)LocalContent;
}

} // namespace caelum::ui
