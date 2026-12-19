// Widget.cpp — 控件树内核(参考实现 Widget.cpp 的收编升级).
//
// 相对参考实现的差异(v2 §3):
//   B1 已内建于参考 CanvasSlot(此处保留)
//   B2 面板绘制/命中改用 Z 序索引缓存(稳态零排序)
//   B3 测量缓存(约束 + MeasureVersion)
//   B5 命中测试补可见性判定
//   B6 SetRenderTransform 产生失效
//   B7 EVisibility 三态(Collapsed 不参与布局/绘制/命中)
//   新增: 状态位(SetStateBits/OnStateChanged)、结构变更通知、UiId、悬空防护.
// 评审修复: P0-1 延迟销毁(Paint 无关, 见 Slot/DestroyQueue)/ P2-4 局部坐标
// 命中判定 / P2-6 去 RTTI(AsPanelSlot)/ P2-7 FindById 通用遍历 /
// P2-9 局部重绘(分段缓存: 自身 OnPaint 缓存, 子级始终遍历).

#include <caelum/Widget.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/WidgetGeometry.hpp>

#include <caelum/Error.hpp>
#include <caelum/impl/DestroyQueue.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace caelum::ui {

namespace {

// 布局缓存相关失效(使测量缓存作废的原因; 纯 Paint/HitTest 不重测).
constexpr EInvalidationReason LayoutInvalidationReasons =
    EInvalidationReason::IVisual | EInvalidationReason::Visibility | EInvalidationReason::ChildOrder;

// 挂接前置校验: 必须在插槽创建/所有权转移之前完成 —— 否则异常路径会
// 双重释放已挂接控件或破坏祖先链(§2.1 所有权不变式).
void ValidateAttach(Widget const& Parent, Widget const* Child)
{
    if (!Child)
    {
        ThrowInvalidArgument("Cannot attach a null widget");
    }
    if (Child->GetSlot())
    {
        ThrowInvalidArgument("Widget is already attached");
    }
    for (Widget const* Ancestor = &Parent; Ancestor;)
    {
        if (Ancestor == Child)
        {
            ThrowInvalidArgument("Widget attachment would create a cycle");
        }
        Slot const* AncestorSlot = Ancestor->GetSlot();
        Ancestor = AncestorSlot ? AncestorSlot->GetParent() : nullptr;
    }
}

} // namespace

// 已脱离控件删除器(评审 P0-1): 派发中 → 转入根延迟销毁队列; 否则立即析构.
void WidgetDeleter::operator()(Widget* W) const noexcept
{
    std::unique_ptr<Widget> Owned(W);
    try
    {
        if (Queue && Queue->IsDispatching())
        {
            Queue->Pending.push_back(std::move(Owned));
            return;
        }
    }
    catch (...)
    {
        // 入队失败(分配异常): 走下方立即析构, 不泄漏.
    }
}

Widget::~Widget()
{
    // 控件必须经插槽脱离后再销毁(插槽独占所有权; 悬挂的挂接是使用错误).
    CAELUM_ASSERT(ParentSlot_ == nullptr, "Widget destroyed while still attached to a slot");
}

// ============================ 可见性与状态 ================================

void Widget::SetVisibility(EVisibility Value) noexcept
{
    if (Visibility_ == Value)
    {
        return;
    }
    // Collapsed 切换影响父布局(§2.1 三态): 联动 IVisual 使父重排.
    const bool LayoutAffected =
        Value == EVisibility::Collapsed || Visibility_ == EVisibility::Collapsed;
    Visibility_ = Value;
    Invalidate(EInvalidationReason::Visibility |
               (LayoutAffected ? EInvalidationReason::IVisual : EInvalidationReason::None));
}

void Widget::SetStateBits(EWidgetState Bits, bool Set)
{
    const EWidgetState Old = State_;
    EWidgetState New = Set ? (Old | Bits) : (Old & static_cast<EWidgetState>(~static_cast<std::uint16_t>(Bits)));
    if (New == Old)
    {
        return;
    }
    State_ = New;
    OnStateChanged(Old, New);
}

void Widget::OnStateChanged(EWidgetState OldState, EWidgetState NewState)
{
    (void)OldState;
    (void)NewState;
    // 状态驱动视觉(样式伪类 §8.1): 默认让 Paint 失效.
    Invalidate(EInvalidationReason::Paint);
}

void Widget::SetEnabled(bool Value) noexcept
{
    if (Enabled_ == Value)
    {
        return;
    }
    Enabled_ = Value;
    SetStateBits(EWidgetState::Disabled, !Value);
    Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
}

bool Widget::IsEffectivelyEnabled() const noexcept
{
    for (Widget const* W = this; W; W = W->GetParent())
    {
        if (!W->Enabled_)
        {
            return false;
        }
    }
    return true;
}

void Widget::SetAcceptEvents(bool Value) noexcept
{
    if (AcceptEvents_ == Value)
    {
        return;
    }
    AcceptEvents_ = Value;
    Invalidate(EInvalidationReason::HitTest);
}

void Widget::SetFocusable(bool Value) noexcept
{
    Focusable_ = Value;
}

// ============================ 透明度与变换 ==================================

void Widget::SetOpacity(float Value)
{
    if (!std::isfinite(Value) || Value < 0 || Value > 1)
    {
        ThrowInvalidArgument("Opacity must be finite and within [0, 1]");
    }
    if (Opacity_ == Value)
    {
        return;
    }
    Opacity_ = Value;
    Invalidate(EInvalidationReason::Paint);
}

void Widget::SetEnableOuterRender(bool Value) noexcept
{
    if (EnableOuterRender_ == Value)
    {
        return;
    }
    EnableOuterRender_ = Value;
    Invalidate(EInvalidationReason::Clipping);
}

void Widget::SetRenderTransform(RenderTransform Value) noexcept
{
    if (RenderTransform_ == Value)
    {
        return;
    }
    RenderTransform_ = Value;
    // B6: 变换同时影响渲染顶点与命中测试(§2.1).
    Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
}

void Widget::SetPivot(Vec2f Value) noexcept
{
    if (RenderTransform_.Pivot == Value)
    {
        return;
    }
    RenderTransform_.Pivot = Value;
    // 评审 P3: 轴心参与渲染变换烘焙与命中求逆, 变化须失效.
    Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
}

void Widget::SetRotation(float Value)
{
    if (!std::isfinite(Value))
    {
        ThrowInvalidArgument("Rotation must be finite");
    }
    if (RenderTransform_.Rotation == Value)
    {
        return;
    }
    RenderTransform_.Rotation = Value;
    Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
}

// ============================ 边界与布局参数 =================================

void Widget::SetBounds(Rect Value)
{
    ValidateLayoutBounds(Value);
    Bounds_ = Value;
    Invalidate(EInvalidationReason::IVisual);
}

void Widget::SetLayout(Layout const& Value)
{
    Value.Validate();
    if (auto* Slot = ParentSlot_ ? ParentSlot_->AsPanelSlot() : nullptr)
    {
        Slot->SetLayout(Value);
    }
    else if (ParentSlot_)
    {
        ThrowLogicError("Parent slot does not support anchors");
    }
    else
    {
        PendingAnchor_ = Value;
    }
    Invalidate(EInvalidationReason::IVisual);
}

Layout const& Widget::GetLayout() const noexcept
{
    if (auto const* Slot = ParentSlot_ ? ParentSlot_->AsPanelSlot() : nullptr)
    {
        return Slot->GetLayout();
    }
    static Layout const DefaultLayout;
    return PendingAnchor_ ? *PendingAnchor_ : DefaultLayout;
}

bool Widget::HasLayout() const noexcept
{
    if (auto const* Slot = ParentSlot_ ? ParentSlot_->AsPanelSlot() : nullptr)
    {
        return Slot->HasLayout();
    }
    return PendingAnchor_.has_value();
}

void Widget::ClearLayout() noexcept
{
    if (auto* Slot = ParentSlot_ ? ParentSlot_->AsPanelSlot() : nullptr)
    {
        Slot->ClearLayout();
    }
    PendingAnchor_.reset();
    Invalidate(EInvalidationReason::IVisual);
}

std::optional<Layout> Widget::TakePendingAnchor() noexcept
{
    auto Result = std::move(PendingAnchor_);
    PendingAnchor_.reset();
    return Result;
}

// ============================ 失效(§3.3) =====================================

void Widget::Invalidate(EInvalidationReason Reason) noexcept
{
    Reason = NormalizeInvalidation(Reason);
    if (Reason == EInvalidationReason::None)
    {
        return;
    }
    const EInvalidationReason Combined = Invalidation_ | Reason;
    if (Combined == Invalidation_)
    {
        return;
    }
    Invalidation_ = Combined;
    // B3: 布局相关失效使测量缓存作废(子树版本语义).
    if (HasInvalidation(Reason, LayoutInvalidationReasons))
    {
        ++MeasureVersion_;
    }
    OnInvalidated(Reason);
    if (ParentSlot_)
    {
        ParentSlot_->GetParent()->Invalidate(Reason);
    }
    else if (HasInvalidation(Reason, EInvalidationReason::ChildOrder))
    {
        // 结构变更到达最顶控件 → 悬空防护置位(§5.2).
        OnTreeStructureChanged();
    }
}

void Widget::ConsumeInvalidation(EInvalidationReason Reason) const noexcept
{
    Invalidation_ = Invalidation_ & ~Reason;
}

// ============================ 布局(§3.1) =====================================

Vec2f Widget::Measure(MeasureConstraints Constraints) const
{
    ValidateConstraints(Constraints);
    // 测量缓存: (约束 + 版本) 命中即跳过整棵子树(§3.1).
    if (MeasureCache_.Valid && MeasureCache_.Version == MeasureVersion_ &&
        MeasureCache_.Key == Constraints)
    {
        return MeasureCache_.Desired;
    }
    const Vec2f Desired = OnMeasure(Constraints);
    ValidateLayoutSize(Desired);
    MeasureCache_ = {true, MeasureVersion_, Constraints, Desired};
    return Desired;
}

Vec2f Widget::OnMeasure(MeasureConstraints) const
{
    return {};
}

void Widget::Arrange(Rect Value)
{
    ConsumeInvalidation(EInvalidationReason::IVisual);
    ValidateLayoutBounds(Value);
    Bounds_ = Value;
    const Rect LocalContent{0, 0, Bounds_.W, Bounds_.H};
    OnArrange(LocalContent);
    ArrangeChildren(LocalContent);
}

void Widget::OnArrange(Rect)
{
}

// ============================ 绘制(§4) ======================================

void Widget::Paint(PaintContext& Context) const
{
    // 参考语义: 帧内绘制路径消费 Paint 族失效(保留模式).
    const bool NeedsRepaint = IsInvalidated(PaintInvalidationReasons);
    ConsumeInvalidation(EInvalidationReason::Paint | EInvalidationReason::Visibility |
                        EInvalidationReason::ChildOrder | EInvalidationReason::Clipping |
                        EInvalidationReason::HitTest | EInvalidationReason::Style);
    if (!IsVisible())
    {
        return;
    }

    const Transform WrapperTransform =
        WidgetGeometry::ComputeRenderTransform(Bounds_, RenderTransform_);
    const bool ClipsSelf = ShouldClipSelf();

    // 局部重绘(评审 P2-9): 自身绘制以分段缓存记录/重发射(包装空间 →
    // 按当前含祖先的变换/透明度烘焙); 子级始终继续遍历, 各自决定脏/缓存.
    if (NeedsRepaint)
    {
        Context.BeginSegment();   // 包装基准 = 当前祖先链(不含自身 wrapper)
    }
    Context.PushTransform(WrapperTransform);
    if (ClipsSelf)
    {
        try
        {
            Context.PushClip({0, 0, Bounds_.W, Bounds_.H}, EnableOuterRender_);
        }
        catch (...)
        {
            Context.PopTransform();
            throw;
        }
    }
    try
    {
        Context.PushOpacity(Opacity_);
    }
    catch (...)
    {
        if (ClipsSelf)
        {
            Context.PopClip();
        }
        Context.PopTransform();
        throw;
    }
    try
    {
        if (NeedsRepaint)
        {
            OnPaint(Context);
        }
        else if (PaintCache_.Valid)
        {
            Context.AppendCachedSegment(PaintCache_);
        }
        PaintChildren(Context);
    }
    catch (...)
    {
        Context.PopOpacity();
        if (ClipsSelf)
        {
            Context.PopClip();
        }
        Context.PopTransform();
        throw;
    }
    Context.PopOpacity();
    if (ClipsSelf)
    {
        Context.PopClip();
    }
    Context.PopTransform();
    if (NeedsRepaint)
    {
        Context.EndSegment(PaintCache_);
    }
}

void Widget::OnPaint(PaintContext&) const
{
}

// ============================ 命中测试(§5.2) =================================

bool Widget::ContainsPoint(Point Point_) const noexcept
{
    return Point_.X >= Bounds_.X && Point_.Y >= Bounds_.Y &&
           Point_.X < Bounds_.X + Bounds_.W && Point_.Y < Bounds_.Y + Bounds_.H;
}

Widget const* Widget::HitTest(Point Point_) const
{
    if (!IsVisible())
    {
        return nullptr;
    }
    // 渲染变换只影响渲染与命中(§2.1/§4.4 同源): 父坐标 → 局部坐标.
    const Transform LocalToParent =
        WidgetGeometry::ComputeRenderTransform(Bounds_, RenderTransform_);
    const Point Local = WidgetGeometry::Invert(LocalToParent).TransformPoint(Point_);
    // 自身矩形裁剪(局部坐标半开区间, 评审 P2-4 统一判定).
    if (!ContainsLocalPoint(Local))
    {
        return nullptr;
    }
    if (Widget const* ChildHit = HitTestChildren(Local))
    {
        return ChildHit;
    }
    // B5: 不可见已在上方判定; AcceptEvents 为假时穿透(参考语义).
    if (!AcceptEvents_)
    {
        return nullptr;
    }
    return this;
}

Widget* Widget::HitTest(Point Point_)
{
    return const_cast<Widget*>(std::as_const(*this).HitTest(Point_));
}

Point Widget::LocalizePoint(Point Point_) const noexcept
{
    // 沿祖先链累乘局部->父变换, 再求逆(§4.3, 参考实现原样).
    Transform ToRoot{};
    for (Widget const* Current = this; Current;)
    {
        ToRoot = WidgetGeometry::ComputeRenderTransform(Current->Bounds_, Current->RenderTransform_)
                     .Compose(ToRoot);
        Slot const* CurrentSlot = Current->GetSlot();
        Current = CurrentSlot ? CurrentSlot->GetParent() : nullptr;
    }
    return WidgetGeometry::Invert(ToRoot).TransformPoint(Point_);
}

bool Widget::IsAttachedTo(Widget const* Root) const noexcept
{
    for (Widget const* W = this; W; W = W->GetParent())
    {
        if (W == Root)
        {
            return true;
        }
    }
    return false;
}

// ============================ 结构变更通知 ===================================

void Widget::NotifyTreeStructureChanged() noexcept
{
    Widget* Top = this;
    while (Top->GetParent())
    {
        Top = Top->GetParent();
    }
    Top->OnTreeStructureChanged();
}

void Widget::NotifyChildDetached(Widget const* Child) noexcept
{
    Widget* Top = this;
    while (Top->GetParent())
    {
        Top = Top->GetParent();
    }
    Top->OnChildDetached(Child);
}

// ============================ 按 id 查找(评审 P2-7 通用遍历) ===================

Widget* Widget::FindById(StringId Id) noexcept
{
    if (!Id.Valid())
    {
        return nullptr;
    }
    if (Id_ == Id)
    {
        return this;
    }
    for (std::size_t I = 0, N = GetChildCount(); I < N; ++I)
    {
        if (Widget* Child = GetChildAt(I))
        {
            if (Widget* Found = Child->FindById(Id))
            {
                return Found;
            }
        }
    }
    return nullptr;
}

Widget const* Widget::FindById(StringId Id) const noexcept
{
    if (!Id.Valid())
    {
        return nullptr;
    }
    if (Id_ == Id)
    {
        return this;
    }
    for (std::size_t I = 0, N = GetChildCount(); I < N; ++I)
    {
        if (Widget const* Child = GetChildAt(I))
        {
            if (Widget const* Found = Child->FindById(Id))
            {
                return Found;
            }
        }
    }
    return nullptr;
}

// ============================ 输入钩子默认实现 =================================

EventReply Widget::OnPointerDown(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerUp(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerClicked(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerMoved(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerEnter(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerLeave(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnPointerWheel(UiPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnKeyDown(UiKeyEvent const&)
{
    return EventReplyUnhandled;
}
EventReply Widget::OnKeyUp(UiKeyEvent const&)
{
    return EventReplyUnhandled;
}

// ============================ ContentWidget ==================================

LeafSlot& ContentWidget::AddSlotImpl(std::unique_ptr<Widget> Child)
{
    ValidateAttach(*this, Child.get());
    auto NewSlot = std::make_unique<LeafSlot>(*this, std::move(Child));
    NewSlot->SetLayoutEnabled(true);
    ChildSlot_ = std::move(NewSlot);
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
    return *ChildSlot_;
}

void ContentWidget::SetChildImpl(std::unique_ptr<Widget> Child)
{
    ValidateAttach(*this, Child.get());
    if (!Child)
    {
        ChildSlot_.reset();
        Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
        NotifyTreeStructureChanged();
        return;
    }
    auto NewSlot = std::make_unique<LeafSlot>(*this, std::move(Child));
    ChildSlot_ = std::move(NewSlot);
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
}

DetachedWidget ContentWidget::TakeChild() noexcept
{
    if (!ChildSlot_)
    {
        return DetachedWidget{};
    }
    auto Result = ChildSlot_->TakeChild();
    ChildSlot_.reset();
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
    return Result;
}

Vec2f ContentWidget::OnMeasure(MeasureConstraints Constraints) const
{
    if (!ChildSlot_)
    {
        return {};
    }
    return ChildSlot_->Measure(Constraints);
}

void ContentWidget::PaintChildren(PaintContext& Context) const
{
    if (Widget const* Child = GetChild())
    {
        Child->Paint(Context);
    }
}

void ContentWidget::ArrangeChildren(Rect Content)
{
    if (ChildSlot_)
    {
        ChildSlot_->Arrange(Content);
    }
}

Widget const* ContentWidget::HitTestChildren(Point Point_) const
{
    Widget const* Child = GetChild();
    if (!Child)
    {
        return nullptr;
    }
    // 轴对齐快剔除仅对单位变换成立(§4.4 同源); 门槛用子控件自身矩形
    // (输入已是父局部坐标; 子控件矩形即其在该坐标系的外接盒).
    if (!Child->IsEnableOuterRender() && Child->GetRenderTransform().IsIdentity() &&
        !Child->ContainsPoint(Point_))
    {
        return nullptr;
    }
    return Child->HitTest(Point_);
}

// ============================ PanelWidget ====================================

std::unique_ptr<PanelSlot> PanelWidget::CreateSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<PanelSlot>(*this, std::move(Child));
}

PanelSlot& PanelWidget::AddSlotImpl(std::unique_ptr<Widget> Child)
{
    ValidateAttach(*this, Child.get());
    auto NewSlot = CreateSlot(std::move(Child));
    Slots_.push_back(std::move(NewSlot));
    ZOrderDirty_ = true;
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
    return *Slots_.back();
}

Widget& PanelWidget::AddChildImpl(std::unique_ptr<Widget> Child)
{
    return *AddSlotImpl(std::move(Child)).GetChild();
}

std::size_t PanelWidget::GetChildCount() const noexcept
{
    return static_cast<std::size_t>(std::count_if(Slots_.begin(), Slots_.end(),
        [](auto const& ChildSlot) { return ChildSlot->GetChild() != nullptr; }));
}

std::size_t PanelWidget::GetChildSlotIndex(std::size_t Index) const
{
    for (std::size_t SlotIndex = 0; SlotIndex < Slots_.size(); ++SlotIndex)
    {
        if (Slots_[SlotIndex]->GetChild())
        {
            if (Index == 0)
            {
                return SlotIndex;
            }
            --Index;
        }
    }
    ThrowOutOfRange("Invalid widget child index");
}

Widget& PanelWidget::GetChild(std::size_t Index)
{
    return *Slots_[GetChildSlotIndex(Index)]->GetChild();
}

Widget const& PanelWidget::GetChild(std::size_t Index) const
{
    return *Slots_[GetChildSlotIndex(Index)]->GetChild();
}

PanelSlot& PanelWidget::GetChildSlot(std::size_t Index)
{
    return *Slots_[GetChildSlotIndex(Index)];
}

PanelSlot const& PanelWidget::GetChildSlot(std::size_t Index) const
{
    return *Slots_[GetChildSlotIndex(Index)];
}

PanelSlot& PanelWidget::GetSlot(std::size_t Index)
{
    if (Index >= Slots_.size())
    {
        ThrowOutOfRange("Invalid widget slot index");
    }
    return *Slots_[Index];
}

PanelSlot const& PanelWidget::GetSlot(std::size_t Index) const
{
    if (Index >= Slots_.size())
    {
        ThrowOutOfRange("Invalid widget slot index");
    }
    return *Slots_[Index];
}

PanelSlot* PanelWidget::GetSlotForChild(Widget const& Child) noexcept
{
    for (auto const& ChildSlot : Slots_)
    {
        if (ChildSlot->GetChild() == &Child)
        {
            return ChildSlot.get();
        }
    }
    return nullptr;
}

PanelSlot const* PanelWidget::GetSlotForChild(Widget const& Child) const noexcept
{
    for (auto const& ChildSlot : Slots_)
    {
        if (ChildSlot->GetChild() == &Child)
        {
            return ChildSlot.get();
        }
    }
    return nullptr;
}

Widget* PanelWidget::GetChildAt(std::size_t Index) noexcept
{
    std::size_t Seen = 0;
    for (auto const& ChildSlot : Slots_)
    {
        if (Widget* Child = ChildSlot->GetChild())
        {
            if (Seen == Index)
            {
                return Child;
            }
            ++Seen;
        }
    }
    return nullptr;
}

Widget const* PanelWidget::GetChildAt(std::size_t Index) const noexcept
{
    std::size_t Seen = 0;
    for (auto const& ChildSlot : Slots_)
    {
        if (Widget const* Child = ChildSlot->GetChild())
        {
            if (Seen == Index)
            {
                return Child;
            }
            ++Seen;
        }
    }
    return nullptr;
}

DetachedWidget PanelWidget::TakeChild(std::size_t Index)
{
    const std::size_t SlotIndex = GetChildSlotIndex(Index);
    auto Result = Slots_[SlotIndex]->TakeChild();
    Slots_.erase(Slots_.begin() + static_cast<std::ptrdiff_t>(SlotIndex));
    ZOrderDirty_ = true;
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
    return Result;
}

void PanelWidget::RemoveSlot(std::size_t Index)
{
    if (Index >= Slots_.size())
    {
        ThrowOutOfRange("Invalid widget slot index");
    }
    Slots_.erase(Slots_.begin() + static_cast<std::ptrdiff_t>(Index));
    ZOrderDirty_ = true;
    Invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    NotifyTreeStructureChanged();
}

void PanelWidget::ClearChildren()
{
    while (!Slots_.empty())
    {
        RemoveSlot(0);
    }
}

Vec2f PanelWidget::OnMeasure(MeasureConstraints Constraints) const
{
    Vec2f Desired{};
    for (auto const& ChildSlot : Slots_)
    {
        Widget const* Child = ChildSlot->GetChild();
        if (!Child || Child->GetVisibility() == EVisibility::Collapsed)
        {
            continue;   // Collapsed 不参与布局(§2.1)
        }
        const Vec2f ChildDesired = ChildSlot->Measure(Constraints);
        Desired.X = std::max(Desired.X, ChildDesired.X);
        Desired.Y = std::max(Desired.Y, ChildDesired.Y);
    }
    return Desired;
}

void PanelWidget::EnsureZOrder() const
{
    // Z 序缓存: 仅在 ChildOrder 失效(含子槽 Z 序变更经失效上传)时重建(§4.4).
    if (!ZOrderDirty_ && !IsInvalidated(EInvalidationReason::ChildOrder))
    {
        return;
    }
    ZOrder_.resize(Slots_.size());
    std::iota(ZOrder_.begin(), ZOrder_.end(), std::size_t{0});
    std::sort(ZOrder_.begin(), ZOrder_.end(), [this](std::size_t Left, std::size_t Right) {
        const int ZLeft = Slots_[Left]->GetZOrder();
        const int ZRight = Slots_[Right]->GetZOrder();
        return ZLeft != ZRight ? ZLeft < ZRight : Left < Right;   // 平 Z 按添加顺序
    });
    ZOrderDirty_ = false;
}

void PanelWidget::PaintChildren(PaintContext& Context) const
{
    EnsureZOrder();
    for (std::size_t Index : ZOrder_)   // 升序: 值小的在下层先画
    {
        if (Widget const* Child = Slots_[Index]->GetChild())
        {
            Child->Paint(Context);
        }
    }
}

void PanelWidget::ArrangeChildren(Rect Content)
{
    for (auto const& ChildSlot : Slots_)
    {
        ChildSlot->Arrange(Content);
    }
}

Widget const* PanelWidget::HitTestChildren(Point Point_) const
{
    EnsureZOrder();
    for (auto It = ZOrder_.rbegin(); It != ZOrder_.rend(); ++It)   // 降序: 值大的在上层先命中
    {
        Widget const* Child = Slots_[*It]->GetChild();
        if (!Child)
        {
            continue;
        }
        // 轴对齐快剔除仅对单位变换成立(§4.4 同源); 门槛用子控件自身矩形
        // (输入已是父局部坐标; 子控件矩形即其在该坐标系的外接盒).
        if (!Child->IsEnableOuterRender() && Child->GetRenderTransform().IsIdentity() &&
            !Child->ContainsPoint(Point_))
        {
            continue;
        }
        if (Widget const* Hit = Child->HitTest(Point_))
        {
            return Hit;
        }
    }
    return nullptr;
}

} // namespace caelum::ui
