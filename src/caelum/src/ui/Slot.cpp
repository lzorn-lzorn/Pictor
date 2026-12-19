#include <caelum/ui/Slot.hpp>

#include <caelum/ui/Widget.hpp>

#include <caelum/Core/Error.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace caelum::ui {

namespace {

Vec2f GetInsetSize(Padding Insets)
{
    const Vec2f Size{Insets.L + Insets.R, Insets.T + Insets.B};
    ValidateLayoutSize(Size);
    return Size;
}

Vec2f SubtractInsets(Vec2f Size, Padding Insets)
{
    const Vec2f Total = GetInsetSize(Insets);
    return {std::max(0.0f, Size.X - Total.X), std::max(0.0f, Size.Y - Total.Y)};
}

void ValidateAlignment(EAlignment Value)
{
    switch (Value)
    {
    case EAlignment::Start:
    case EAlignment::Center:
    case EAlignment::End:
    case EAlignment::Fill:
        return;
    }
    ThrowInvalidArgument("Unknown alignment");
}

float AlignPosition(float Start, float Available, float Size, EAlignment Value)
{
    if (Value == EAlignment::Center)
    {
        return Start + (Available - Size) * 0.5f;
    }
    if (Value == EAlignment::End)
    {
        return Start + Available - Size;
    }
    return Start;
}

// 无约束的松约束(插槽测量给满父内容尺寸).
MeasureConstraints Loose(Vec2f Available)
{
    return {0, Available.X, 0, Available.Y};
}

} // namespace

Slot::Slot(Widget& Parent, std::unique_ptr<Widget> Child)
    : Parent(&Parent), Child(std::move(Child))
{
    if (!this->Child)
    {
        ThrowInvalidArgument("Cannot attach a null widget");
    }
    if (this->Child->GetSlot())
    {
        ThrowInvalidArgument("Widget is already attached");
    }
    // 即使祖先控件的所有权由调用者持有, 也拒绝形成循环关系.
    for (Widget const* Ancestor = &Parent; Ancestor;)
    {
        if (Ancestor == this->Child.get())
        {
            ThrowInvalidArgument("Widget attachment would create a cycle");
        }
        Slot const* AncestorSlot = Ancestor->GetSlot();
        Ancestor = AncestorSlot ? AncestorSlot->GetParent() : nullptr;
    }
    this->Child->SetParentSlot(this);
    // 挂接前设置的锚点布局迁移到插槽(参考语义).
    if (auto Pending = this->Child->TakePendingAnchor())
    {
        if (auto* AsPanel = dynamic_cast<PanelSlot*>(this))
        {
            AsPanel->SetLayout(*Pending);
        }
        else
        {
            this->Child->SetPendingAnchor(std::move(*Pending));
        }
    }
}

Slot::~Slot()
{
    if (Child)
    {
        // 先通知根(悬空防护: 销毁中的控件即刻清缓存, §5.2), 再解除挂接.
        if (Parent)
        {
            Parent->NotifyChildDetached(Child.get());
        }
        Child->SetParentSlot(nullptr);
        Child->ClearPendingAnchor();
    }
}

std::unique_ptr<Widget> Slot::TakeChild() noexcept
{
    if (Child)
    {
        Child->SetParentSlot(nullptr);
        Child->ClearPendingAnchor();
    }
    return std::move(Child);
}

PanelSlot::PanelSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : Slot(Parent, std::move(Child))
{
    if (auto Pending = GetChild()->TakePendingAnchor())
    {
        Anchor = std::move(*Pending);
        HasAnchor = true;
    }
}

void PanelSlot::SetLayout(Layout const& Value)
{
    Value.Validate();
    Anchor = Value;
    HasAnchor = true;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

void PanelSlot::ClearLayout() noexcept
{
    Anchor = Layout{};
    HasAnchor = false;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

void PanelSlot::SetAutoSize(bool Value) noexcept
{
    EnableAutoSize = Value;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

Vec2f PanelSlot::Measure(MeasureConstraints Constraints) const
{
    ValidateConstraints(Constraints);
    Widget const* ChildWidget = GetChild();
    if (!ChildWidget)
    {
        return {};
    }
    Vec2f Desired = ChildWidget->Measure(Constraints);
    Vec2f Position = ChildWidget->GetBounds().Position();
    if (HasAnchor)
    {
        // 拉伸时请求固有尺寸加边距, 而非可用锚点跨度, 避免期望尺寸依赖分配区域.
        if (Anchor.Anchor.Min.X != Anchor.Anchor.Max.X)
        {
            Desired.X += Anchor.StartMargin.X + Anchor.EndMargin.X;
            Position.X = 0;
        }
        else
        {
            Desired.X = EnableAutoSize ? Desired.X : Anchor.Size.X;
            Position.X = Anchor.Position.X;
        }
        if (Anchor.Anchor.Min.Y != Anchor.Anchor.Max.Y)
        {
            Desired.Y += Anchor.StartMargin.Y + Anchor.EndMargin.Y;
            Position.Y = 0;
        }
        else
        {
            Desired.Y = EnableAutoSize ? Desired.Y : Anchor.Size.Y;
            Position.Y = Anchor.Position.Y;
        }
    }
    if (!std::isfinite(Desired.X) || !std::isfinite(Desired.Y))
    {
        ThrowInvalidArgument("Slot desired size overflow");
    }
    const Vec2f Result{std::max(0.0f, Desired.X) + std::max(0.0f, Position.X),
                       std::max(0.0f, Desired.Y) + std::max(0.0f, Position.Y)};
    ValidateLayoutSize(Result);
    return Result;
}

void PanelSlot::Arrange(Rect ParentContent)
{
    ValidateLayoutBounds(ParentContent);
    Widget* ChildWidget = GetChild();
    if (!ChildWidget)
    {
        return;
    }
    Rect Allocation = ChildWidget->GetBounds();
    if (HasAnchor)
    {
        Layout Rules = Anchor;
        if (EnableAutoSize)
        {
            // 期望尺寸只影响固定轴; 拉伸轴保留边距.
            Rules.Size = ChildWidget->Measure(Loose(ParentContent.SizeOf()));
        }
        Allocation = Rules.CalculateBounds(ParentContent);
        // 同步轴心与旋转到孩子, 供绘制与命中测试使用.
        ChildWidget->SetPivot(Anchor.Pivot);
        ChildWidget->SetRotation(Anchor.Rotation);
    }
    else
    {
        // 无锚点: 渲染变换归控件自身(§2.1 渲染变换只影响渲染与命中,
        // 布局不得覆写), 仅自动尺寸时更新分配.
        if (EnableAutoSize)
        {
            const Vec2f Desired = ChildWidget->Measure(Loose(ParentContent.SizeOf()));
            Allocation.W = Desired.X;
            Allocation.H = Desired.Y;
        }
    }
    ChildWidget->Arrange(Allocation);
}

LeafSlot::LeafSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

void LeafSlot::SetPadding(Padding Value)
{
    ValidateLayoutSize({Value.L, Value.T});
    ValidateLayoutSize({Value.R, Value.B});
    GetInsetSize(Value);
    Insets = Value;
    LayoutEnabled = true;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::SetHorizontalAlignment(EAlignment Value)
{
    ValidateAlignment(Value);
    Horizontal = Value;
    LayoutEnabled = true;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::SetVerticalAlignment(EAlignment Value)
{
    ValidateAlignment(Value);
    Vertical = Value;
    LayoutEnabled = true;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::SetLayoutEnabled(bool Value) noexcept
{
    LayoutEnabled = Value;
    GetParent()->Invalidate(EInvalidationReason::IVisual);
}

Vec2f LeafSlot::Measure(MeasureConstraints Constraints) const
{
    ValidateConstraints(Constraints);
    Widget const* ChildWidget = GetChild();
    if (!ChildWidget)
    {
        return {};
    }
    if (!LayoutEnabled)
    {
        return PanelSlot::Measure(Constraints);
    }
    const Vec2f InnerSize = SubtractInsets({Constraints.MaxW, Constraints.MaxH}, Insets);
    const Vec2f Desired =
        HasLayout() ? PanelSlot::Measure(Loose(InnerSize)) : ChildWidget->Measure(Loose(InnerSize));
    const Vec2f Result = Desired + GetInsetSize(Insets);
    ValidateLayoutSize(Result);
    return Result;
}

void LeafSlot::Arrange(Rect ParentContent)
{
    ValidateLayoutBounds(ParentContent);
    Widget* ChildWidget = GetChild();
    if (!ChildWidget)
    {
        return;
    }
    if (!LayoutEnabled)
    {
        PanelSlot::Arrange(ParentContent);
        return;
    }
    const Vec2f InnerSize = SubtractInsets(ParentContent.SizeOf(), Insets);
    const Rect Inner{ParentContent.X + Insets.L, ParentContent.Y + Insets.T, InnerSize.X, InnerSize.Y};
    ValidateLayoutBounds(Inner);
    if (HasLayout())
    {
        PanelSlot::Arrange(Inner);
        return;
    }
    const Vec2f Desired = ChildWidget->Measure(Loose(InnerSize));
    const float Width = Horizontal == EAlignment::Fill ? Inner.W : std::min(Inner.W, Desired.X);
    const float Height = Vertical == EAlignment::Fill ? Inner.H : std::min(Inner.H, Desired.Y);
    // 渲染变换归控件自身(§2.1), 不在此覆写.
    ChildWidget->Arrange({AlignPosition(Inner.X, Inner.W, Width, Horizontal),
                          AlignPosition(Inner.Y, Inner.H, Height, Vertical), Width, Height});
}

FlexibleSlot::FlexibleSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

} // namespace caelum::ui
