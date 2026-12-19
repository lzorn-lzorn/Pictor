#include <caelum/Slot.hpp>

#include <caelum/Widget.hpp>

#include <caelum/Error.hpp>

#include <caelum/impl/DestroyQueue.hpp>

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

// 挂接时向整个子树下发销毁队列(评审 P0-1): 离线构建的子树(先于祖先入树)
// 在整体挂载时补齐队列, 否则其延迟析构通道为空.
void PropagateDestroyQueue(Widget& W, std::shared_ptr<WidgetDestroyQueue> const& Queue)
{
    if (W.GetDestroyQueue() == Queue)
    {
        return;
    }
    W.SetDestroyQueue(Queue);
    for (std::size_t I = 0, N = W.GetChildCount(); I < N; ++I)
    {
        if (Widget* Child = W.GetChildAt(I))
        {
            PropagateDestroyQueue(*Child, Queue);
        }
    }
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
    // 从树顶继承销毁队列并下发整棵子树(评审 P0-1: 派发中脱离的子树延迟
    // 析构; 离线构建的子树在整体挂载时补齐).
    Widget* Top = &Parent;
    while (Top->GetParent())
    {
        Top = Top->GetParent();
    }
    PropagateDestroyQueue(*this->Child, Top->GetDestroyQueue());
    this->Child->SetParentSlot(this);
    // 挂接前设置的锚点布局由 PanelSlot 构造器迁移(评审 P2-6:
    // 原基类构造器经 dynamic_cast 的迁移分支在构造期恒为 null, 属死代码).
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
        // 派发中 → 转入延迟销毁队列; 否则随本插槽析构(评审 P0-1).
        if (auto const& Queue = Child->GetDestroyQueue(); Queue && Queue->IsDispatching())
        {
            try
            {
                Queue->Pending.push_back(std::move(Child));
                return;
            }
            catch (...)
            {
                // 入队失败: 走下方立即析构.
            }
        }
    }
}

DetachedWidget Slot::TakeChild() noexcept
{
    if (!Child)
    {
        return DetachedWidget{};
    }
    // 先通知(评审 P0-1 修复): 即时清路由层缓存 —— 原实现只在 ~Slot 通知,
    // 而 TakeChild 先移出子控件使 ~Slot 的通知被绕过, 悬空指针只能靠下一次
    // 事件的惰性校验兜底, 晚于延迟销毁冲刷 → 悬垂.
    if (Parent)
    {
        Parent->NotifyChildDetached(Child.get());
    }
    // 捕获销毁队列(评审 P0-1): 删除器在派发中把对象转入延迟销毁队列.
    std::shared_ptr<WidgetDestroyQueue> Queue = Child->GetDestroyQueue();
    Child->SetParentSlot(nullptr);
    Child->ClearPendingAnchor();
    return DetachedWidget{Child.release(), WidgetDeleter{std::move(Queue)}};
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
