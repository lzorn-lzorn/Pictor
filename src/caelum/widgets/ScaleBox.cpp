// ScaleBox.cpp — 缩放框实现(子控件渲染变换缩放).

#include <caelum/widgets/ScaleBox.hpp>

#include <algorithm>

namespace caelum::ui {

void ScaleBox::setScale(Vec2f Value)
{
    if (Scale == Value)
    {
        return;
    }
    Scale = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ScaleBox::setStretch(EScaleStretch Value)
{
    if (Stretch == Value)
    {
        return;
    }
    Stretch = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ScaleBox::setStretchDirection(EStretchDirection Value)
{
    if (Direction == Value)
    {
        return;
    }
    Direction = Value;
    invalidate(EInvalidationReason::IVisual);
}

Vec2f ScaleBox::onMeasure(MeasureConstraints Constraints) const
{
    if (Widget const* Child = child())
    {
        return Child->measure(Constraints);
    }
    return {};
}

void ScaleBox::onArrange(Rect LocalContent)
{
    Widget* ChildWidget = child();
    if (!ChildWidget)
    {
        return;
    }
    Rect const B = bounds();
    Vec2f const Natural = ChildWidget->measure({0, B.W, 0, B.H});
    Vec2f Effective{Scale.x(), Scale.y()};
    if (Stretch != EScaleStretch::None && Natural.x() > 0 && Natural.y() > 0)
    {
        Vec2f FillScale{B.W / Natural.x(), B.H / Natural.y()};
        switch (Stretch)
        {
            case EScaleStretch::Uniform:
                Effective = {std::min(FillScale.x(), FillScale.y()),
                             std::min(FillScale.x(), FillScale.y())};
                break;
            case EScaleStretch::Fill:
                Effective = FillScale;
                break;
            case EScaleStretch::None:
                break;
        }
        if (Direction == EStretchDirection::Horizontal)
        {
            Effective.y() = Scale.y();
        }
        else if (Direction == EStretchDirection::Vertical)
        {
            Effective.x() = Scale.x();
        }
    }
    ChildWidget->setRenderTransform(caelum::ui::RenderTransform{Effective, 0.0f, {0, 0}, {0, 0}});
    // 内容排布: 缩放后尺寸 = 自然尺寸(缩放仅渲染); 居中放置经 LeafSlot 内边距实现
    // (ContentWidget::arrangeChildren 随后按该插槽排布子控件).
    Vec2f const Scaled{Natural.x() * Effective.x(), Natural.y() * Effective.y()};
    Rect const Target{(B.W - Scaled.x()) * 0.5f, (B.H - Scaled.y()) * 0.5f, Natural.x(), Natural.y()};
    if (LeafSlot* Slot = childSlot())
    {
        Slot->setPadding({std::max(0.0f, Target.X), std::max(0.0f, Target.Y), 0, 0});
        Slot->setHorizontalAlignment(EAlignment::Start);
        Slot->setVerticalAlignment(EAlignment::Start);
        Slot->setLayoutEnabled(true);
    }
    (void)LocalContent;
}

} // namespace caelum::ui
