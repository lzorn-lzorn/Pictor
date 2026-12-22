#include <caelum/layout/Slot.hpp>

#include <caelum/widgets/Widget.hpp>

#include <caelum/Error.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace caelum::ui {

namespace {

Vec2f insetsize(Padding Insets)
{
    const Vec2f Size{Insets.L + Insets.R, Insets.T + Insets.B};
    validateLayoutsize(Size);
    return Size;
}

Vec2f subtractInsets(Vec2f Size, Padding Insets)
{
    const Vec2f Total = insetsize(Insets);
    return {std::max(0.0f, Size.x() - Total.x()), std::max(0.0f, Size.y() - Total.y())};
}

// 挂接时向整个子树下发销毁队列(评审 P0-1): 离线构建的子树(先于祖先入树)
// 在整体挂载时补齐队列, 否则其延迟析构通道为空.
void PropagateDestroyQueue(Widget& W, std::shared_ptr<WidgetDestroyQueue> const& Queue)
{
    if (W.destroyQueue() == Queue)
    {
        return;
    }
    W.setDestroyQueue(Queue);
    for (size_t I = 0, N = W.getChildCount(); I < N; ++I)
    {
        if (Widget* Child = W.getChildAt(I))
        {
            PropagateDestroyQueue(*Child, Queue);
        }
    }
}

void validateAlignment(EAlignment Value)
{
    switch (Value)
    {
    case EAlignment::Start:
    case EAlignment::Center:
    case EAlignment::End:
    case EAlignment::Fill:
        return;
    }
    throwInvalidArgument("Unknown alignment");
}

float alignPosition(float Start, float Available, float Size, EAlignment Value)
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
    return {0, Available.x(), 0, Available.y()};
}

} // namespace

Slot::Slot(Widget& Parent, std::unique_ptr<Widget> Child)
    : Parent(&Parent), Child(std::move(Child))
{
    if (!this->Child)
    {
        throwInvalidArgument("Cannot attach a null widget");
    }
    if (this->Child->slot())
    {
        throwInvalidArgument("Widget is already attached");
    }
    // 即使祖先控件的所有权由调用者持有, 也拒绝形成循环关系.
    for (Widget const* Ancestor = &Parent; Ancestor;)
    {
        if (Ancestor == this->Child.get())
        {
            throwInvalidArgument("Widget attachment would create a cycle");
        }
        Slot const* AncestorSlot = Ancestor->slot();
        Ancestor = AncestorSlot ? AncestorSlot->parent() : nullptr;
    }
    // 从树顶继承销毁队列并下发整棵子树(评审 P0-1: 派发中脱离的子树延迟
    // 析构; 离线构建的子树在整体挂载时补齐).
    Widget* Top = &Parent;
    while (Top->parent())
    {
        Top = Top->parent();
    }
    PropagateDestroyQueue(*this->Child, Top->destroyQueue());
    this->Child->setParentSlot(this);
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
            Parent->notifyChildDetached(Child.get());
        }
        Child->setParentSlot(nullptr);
        Child->clearPendingAnchor();
        // 派发中 → 转入延迟销毁队列; 否则随本插槽析构(评审 P0-1).
        if (auto const& Queue = Child->destroyQueue(); Queue && Queue->isDispatching())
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

DetachedWidget Slot::takeChild() noexcept
{
    if (!Child)
    {
        return DetachedWidget{};
    }
    // 先通知(评审 P0-1 修复): 即时清路由层缓存 —— 原实现只在 ~Slot 通知,
    // 而 takeChild 先移出子控件使 ~Slot 的通知被绕过, 悬空指针只能靠下一次
    // 事件的惰性校验兜底, 晚于延迟销毁冲刷 → 悬垂.
    if (Parent)
    {
        Parent->notifyChildDetached(Child.get());
    }
    // 捕获销毁队列(评审 P0-1): 删除器在派发中把对象转入延迟销毁队列.
    std::shared_ptr<WidgetDestroyQueue> Queue = Child->destroyQueue();
    Child->setParentSlot(nullptr);
    Child->clearPendingAnchor();
    return DetachedWidget{Child.release(), WidgetDeleter{std::move(Queue)}};
}

PanelSlot::PanelSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : Slot(Parent, std::move(Child))
{
    if (auto Pending = child()->takePendingAnchor())
    {
        Anchor = std::move(*Pending);
        HasAnchor = true;
    }
}

void PanelSlot::setLayout(Layout const& Value)
{
    Value.validate();
    Anchor = Value;
    HasAnchor = true;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void PanelSlot::clearLayout() noexcept
{
    Anchor = Layout{};
    HasAnchor = false;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void PanelSlot::setAutoSize(bool Value) noexcept
{
    EnableAutosize = Value;
    parent()->invalidate(EInvalidationReason::IVisual);
}

Vec2f PanelSlot::measure(MeasureConstraints Constraints) const
{
    validateConstraints(Constraints);
    Widget const* ChildWidget = child();
    if (!ChildWidget)
    {
        return {};
    }
    Vec2f Desired = ChildWidget->measure(Constraints);
    Vec2f Position = ChildWidget->bounds().position();
    if (HasAnchor)
    {
        // 拉伸时请求固有尺寸加边距, 而非可用锚点跨度, 避免期望尺寸依赖分配区域.
        if (Anchor.Anchor.Min.x() != Anchor.Anchor.Max.x())
        {
            Desired.x() += Anchor.StartMargin.x() + Anchor.EndMargin.x();
            Position.x() = 0;
        }
        else
        {
            Desired.x() = EnableAutosize ? Desired.x() : Anchor.Size.x();
            Position.x() = Anchor.Position.x();
        }
        if (Anchor.Anchor.Min.y() != Anchor.Anchor.Max.y())
        {
            Desired.y() += Anchor.StartMargin.y() + Anchor.EndMargin.y();
            Position.y() = 0;
        }
        else
        {
            Desired.y() = EnableAutosize ? Desired.y() : Anchor.Size.y();
            Position.y() = Anchor.Position.y();
        }
    }
    if (!std::isfinite(Desired.x()) || !std::isfinite(Desired.y()))
    {
        throwInvalidArgument("Slot desired Size overflow");
    }
    const Vec2f Result{std::max(0.0f, Desired.x()) + std::max(0.0f, Position.x()),
                       std::max(0.0f, Desired.y()) + std::max(0.0f, Position.y())};
    validateLayoutsize(Result);
    return Result;
}

void PanelSlot::arrange(Rect ParentContent)
{
    validateLayoutBounds(ParentContent);
    Widget* ChildWidget = child();
    if (!ChildWidget)
    {
        return;
    }
    Rect Allocation = ChildWidget->bounds();
    if (HasAnchor)
    {
        Layout Rules = Anchor;
        if (EnableAutosize)
        {
            // 期望尺寸只影响固定轴; 拉伸轴保留边距.
            Rules.Size = ChildWidget->measure(Loose(ParentContent.sizeOf()));
        }
        Allocation = Rules.calculateBounds(ParentContent);
        // 同步轴心与旋转到孩子, 供绘制与命中测试使用.
        ChildWidget->setPivot(Anchor.Pivot);
        ChildWidget->setRotation(Anchor.Rotation);
    }
    else
    {
        // 无锚点: 渲染变换归控件自身(§2.1 渲染变换只影响渲染与命中,
        // 布局不得覆写), 仅自动尺寸时更新分配.
        if (EnableAutosize)
        {
            const Vec2f Desired = ChildWidget->measure(Loose(ParentContent.sizeOf()));
            Allocation.W = Desired.x();
            Allocation.H = Desired.y();
        }
    }
    ChildWidget->arrange(Allocation);
}

LeafSlot::LeafSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

void LeafSlot::setPadding(Padding Value)
{
    validateLayoutsize({Value.L, Value.T});
    validateLayoutsize({Value.R, Value.B});
    insetsize(Value);
    Insets = Value;
    LayoutEnabled = true;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::setHorizontalAlignment(EAlignment Value)
{
    validateAlignment(Value);
    Horizontal = Value;
    LayoutEnabled = true;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::setVerticalAlignment(EAlignment Value)
{
    validateAlignment(Value);
    Vertical = Value;
    LayoutEnabled = true;
    parent()->invalidate(EInvalidationReason::IVisual);
}

void LeafSlot::setLayoutEnabled(bool Value) noexcept
{
    LayoutEnabled = Value;
    parent()->invalidate(EInvalidationReason::IVisual);
}

Vec2f LeafSlot::measure(MeasureConstraints Constraints) const
{
    validateConstraints(Constraints);
    Widget const* ChildWidget = child();
    if (!ChildWidget)
    {
        return {};
    }
    if (!LayoutEnabled)
    {
        return PanelSlot::measure(Constraints);
    }
    const Vec2f Innersize = subtractInsets({Constraints.MaxW, Constraints.MaxH}, Insets);
    const Vec2f Desired =
        hasLayout() ? PanelSlot::measure(Loose(Innersize)) : ChildWidget->measure(Loose(Innersize));
    const Vec2f Result = Desired + insetsize(Insets);
    validateLayoutsize(Result);
    return Result;
}

void LeafSlot::arrange(Rect ParentContent)
{
    validateLayoutBounds(ParentContent);
    Widget* ChildWidget = child();
    if (!ChildWidget)
    {
        return;
    }
    if (!LayoutEnabled)
    {
        // 单子内容语义: 未配置布局时子控件填满父内容区(ContentWidget 约定);
        // 旧实现委托 PanelSlot::arrange, 其无锚点且非自动尺寸时保持 0×0,
        // 导致 Panel/Button 内未配置布局的子控件塌成零尺寸.
        ChildWidget->arrange(ParentContent);
        return;
    }
    const Vec2f Innersize = subtractInsets(ParentContent.sizeOf(), Insets);
    const Rect Inner{ParentContent.X + Insets.L, ParentContent.Y + Insets.T, Innersize.x(), Innersize.y()};
    validateLayoutBounds(Inner);
    if (hasLayout())
    {
        PanelSlot::arrange(Inner);
        return;
    }
    const Vec2f Desired = ChildWidget->measure(Loose(Innersize));
    const float Width = Horizontal == EAlignment::Fill ? Inner.W : std::min(Inner.W, Desired.x());
    const float Height = Vertical == EAlignment::Fill ? Inner.H : std::min(Inner.H, Desired.y());
    // 渲染变换归控件自身(§2.1), 不在此覆写.
    ChildWidget->arrange({alignPosition(Inner.X, Inner.W, Width, Horizontal),
                          alignPosition(Inner.Y, Inner.H, Height, Vertical), Width, Height});
}

FlexibleSlot::FlexibleSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

} // namespace caelum::ui
