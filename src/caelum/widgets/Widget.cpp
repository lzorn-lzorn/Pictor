// Widget.cpp — 控件树内核(参考实现 Widget.cpp 的收编升级).
//
// 相对参考实现的差异(v2 §3):
//   B1 已内建于参考 CanvasSlot(此处保留)
//   B2 面板绘制/命中改用 Z 序索引缓存(稳态零排序)
//   B3 测量缓存(约束 + measureVersion)
//   B5 命中测试补可见性判定
//   B6 setRenderTransform 产生失效
//   B7 EVisibility 三态(Collapsed 不参与布局/绘制/命中)
//   新增: 状态位(setStateBits/onStateChanged)、结构变更通知、UIId、悬空防护.
// 评审修复: P0-1 延迟销毁(paint 无关, 见 Slot/DestroyQueue)/ P2-4 局部坐标
// 命中判定 / P2-6 去 RTTI(asPanelSlot)/ P2-7 findById 通用遍历 /
// P2-9 局部重绘(分段缓存: 自身 onPaint 缓存, 子级始终遍历).

#include <caelum/widgets/Widget.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/layout/WidgetGeometry.hpp>

#include <caelum/Error.hpp>
#include <caelum/impl/DestroyQueue.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace caelum::ui {

namespace {

// 布局缓存相关失效(使测量缓存作废的原因; 纯 paint/hitTest 不重测).
constexpr EInvalidationReason LayoutInvalidationReasons =
    EInvalidationReason::IVisual | EInvalidationReason::Visibility | EInvalidationReason::ChildOrder;

// 挂接前置校验: 必须在插槽创建/所有权转移之前完成 —— 否则异常路径会
// 双重释放已挂接控件或破坏祖先链(§2.1 所有权不变式).
void validateattach(Widget const& Parent, Widget const* Child)
{
    if (!Child)
    {
        throwInvalidArgument("Cannot attach a null widget");
    }
    if (Child->slot())
    {
        throwInvalidArgument("Widget is already attached");
    }
    for (Widget const* Ancestor = &Parent; Ancestor;)
    {
        if (Ancestor == Child)
        {
            throwInvalidArgument("Widget attachment would create a cycle");
        }
        Slot const* AncestorSlot = Ancestor->slot();
        Ancestor = AncestorSlot ? AncestorSlot->parent() : nullptr;
    }
}

} // namespace

// 已脱离控件删除器(评审 P0-1): 派发中 → 转入根延迟销毁队列; 否则立即析构.
void WidgetDeleter::operator()(Widget* W) const noexcept
{
    std::unique_ptr<Widget> Owned(W);
    try
    {
        if (Queue && Queue->isDispatching())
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
    CAELUM_ASSERT(ParentSlot == nullptr, "Widget destroyed while still attached to a slot");
}

// ============================ DPI ==========================================

float Widget::effectiveDpiScale() const noexcept
{
    Widget const* W = this;
    while (W->parent())
    {
        W = W->parent();
    }
    return W->dpiScale();
}

// ============================ 可见性与状态 ================================

void Widget::setVisibility(EVisibility Value) noexcept
{
    if (Visibility == Value)
    {
        return;
    }
    // Collapsed 切换影响父布局(§2.1 三态): 联动 IVisual 使父重排.
    const bool LayoutAffected =
        Value == EVisibility::Collapsed || Visibility == EVisibility::Collapsed;
    Visibility = Value;
    invalidate(EInvalidationReason::Visibility |
               (LayoutAffected ? EInvalidationReason::IVisual : EInvalidationReason::None));
}

void Widget::setStateBits(EWidgetState Bits, bool Set)
{
    const EWidgetState Old = State;
    EWidgetState New = Set ? (Old | Bits) : (Old & static_cast<EWidgetState>(~static_cast<uint16_t>(Bits)));
    if (New == Old)
    {
        return;
    }
    State = New;
    onStateChanged(Old, New);
}

void Widget::onStateChanged(EWidgetState OldState, EWidgetState NewState)
{
    (void)OldState;
    (void)NewState;
    // 状态驱动视觉(样式伪类 §8.1): 默认让 paint 失效.
    invalidate(EInvalidationReason::Paint);
}

void Widget::setEnabled(bool Value) noexcept
{
    if (Enabled == Value)
    {
        return;
    }
    Enabled = Value;
    setStateBits(EWidgetState::Disabled, !Value);
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

bool Widget::isEffectivelyEnabled() const noexcept
{
    for (Widget const* W = this; W; W = W->parent())
    {
        if (!W->Enabled)
        {
            return false;
        }
    }
    return true;
}

void Widget::setAcceptEvents(bool Value) noexcept
{
    if (AcceptEvents == Value)
    {
        return;
    }
    AcceptEvents = Value;
    invalidate(EInvalidationReason::hitTest);
}

void Widget::setFocusable(bool Value) noexcept
{
    Focusable = Value;
}

// ============================ 透明度与变换 ==================================

void Widget::setOpacity(float Value)
{
    if (!std::isfinite(Value) || Value < 0 || Value > 1)
    {
        throwInvalidArgument("Opacity must be finite and within [0, 1]");
    }
    if (Opacity == Value)
    {
        return;
    }
    Opacity = Value;
    invalidate(EInvalidationReason::Paint);
}

void Widget::setEnableOuterRender(bool Value) noexcept
{
    if (EnableOuterRender == Value)
    {
        return;
    }
    EnableOuterRender = Value;
    invalidate(EInvalidationReason::Clipping);
}

void Widget::setRenderTransform(caelum::ui::RenderTransform Value) noexcept
{
    if (RenderTransform == Value)
    {
        return;
    }
    RenderTransform = Value;
    // B6: 变换同时影响渲染顶点与命中测试(§2.1).
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

void Widget::setPivot(Vec2f Value) noexcept
{
    if (RenderTransform.Pivot == Value)
    {
        return;
    }
    RenderTransform.Pivot = Value;
    // 评审 P3: 轴心参与渲染变换烘焙与命中求逆, 变化须失效.
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

void Widget::setRotation(float Value)
{
    if (!std::isfinite(Value))
    {
        throwInvalidArgument("rotation must be finite");
    }
    if (RenderTransform.Rotation == Value)
    {
        return;
    }
    RenderTransform.Rotation = Value;
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

// ============================ 边界与布局参数 =================================

void Widget::setBounds(Rect Value)
{
    validateLayoutBounds(Value);
    Bounds = Value;
    invalidate(EInvalidationReason::IVisual);
}

void Widget::setLayout(Layout const& Value)
{
    Value.validate();
    if (auto* Slot = ParentSlot ? ParentSlot->asPanelSlot() : nullptr)
    {
        Slot->setLayout(Value);
    }
    else if (ParentSlot)
    {
        throwLogicError("Parent slot does not support anchors");
    }
    else
    {
        PendingAnchor = Value;
    }
    invalidate(EInvalidationReason::IVisual);
}

Layout const& Widget::layout() const noexcept
{
    if (auto const* Slot = ParentSlot ? ParentSlot->asPanelSlot() : nullptr)
    {
        return Slot->layout();
    }
    static Layout const DefaultLayout;
    return PendingAnchor ? *PendingAnchor : DefaultLayout;
}

bool Widget::hasLayout() const noexcept
{
    if (auto const* Slot = ParentSlot ? ParentSlot->asPanelSlot() : nullptr)
    {
        return Slot->hasLayout();
    }
    return PendingAnchor.has_value();
}

void Widget::clearLayout() noexcept
{
    if (auto* Slot = ParentSlot ? ParentSlot->asPanelSlot() : nullptr)
    {
        Slot->clearLayout();
    }
    PendingAnchor.reset();
    invalidate(EInvalidationReason::IVisual);
}

std::optional<Layout> Widget::takePendingAnchor() noexcept
{
    auto Result = std::move(PendingAnchor);
    PendingAnchor.reset();
    return Result;
}

// ============================ 失效(§3.3) =====================================

void Widget::invalidate(EInvalidationReason Reason) noexcept
{
    Reason = normalizeInvalidation(Reason);
    if (Reason == EInvalidationReason::None)
    {
        return;
    }
    const EInvalidationReason Combined = Invalidation | Reason;
    if (Combined == Invalidation)
    {
        return;
    }
    Invalidation = Combined;
    // B3: 布局相关失效使测量缓存作废(子树版本语义).
    if (hasInvalidation(Reason, LayoutInvalidationReasons))
    {
        ++measureVersion;
    }
    oninvalidated(Reason);
    if (ParentSlot)
    {
        ParentSlot->parent()->invalidate(Reason);
    }
    else if (hasInvalidation(Reason, EInvalidationReason::ChildOrder))
    {
        // 结构变更到达最顶控件 → 悬空防护置位(§5.2).
        onTreeStructureChanged();
    }
}

void Widget::consumeInvalidation(EInvalidationReason Reason) const noexcept
{
    Invalidation = Invalidation & ~Reason;
}

// ============================ 布局(§3.1) =====================================

Vec2f Widget::measure(MeasureConstraints Constraints) const
{
    validateConstraints(Constraints);
    // 测量缓存: (约束 + 版本) 命中即跳过整棵子树(§3.1).
    if (measureCache.Valid && measureCache.Version == measureVersion &&
        measureCache.Key == Constraints)
    {
        return measureCache.Desired;
    }
    const Vec2f Desired = onMeasure(Constraints);
    validateLayoutsize(Desired);
    measureCache = {true, measureVersion, Constraints, Desired};
    return Desired;
}

Vec2f Widget::onMeasure(MeasureConstraints) const
{
    return {};
}

void Widget::arrange(Rect Value)
{
    consumeInvalidation(EInvalidationReason::IVisual);
    validateLayoutBounds(Value);
    if (Bounds.W != Value.W || Bounds.H != Value.H)
    {
        // 评审 2026-12-23 实机: 边界**尺寸**变化必须置 Paint —— 分段缓存与
        // 批次裁剪按局部空间以旧尺寸录制, 干净控件重发射只会得到旧尺寸几何
        // (窗口 resize 后背景图不随窗口缩放、按钮几何陈旧被新裁剪矩形切掉).
        // 纯位移变化无需重录(P0-1 局部空间缓存经 wrapper 重烘焙已覆盖, 回归
        // 测试 P0SegmentCacheReplayPreservesWidgetSpaceAfterMove 守护).
        invalidate(EInvalidationReason::Paint);
    }
    Bounds = Value;
    const Rect LocalContent{0, 0, Bounds.W, Bounds.H};
    onArrange(LocalContent);
    arrangeChildren(LocalContent);
}

void Widget::onArrange(Rect)
{
}

// ============================ 绘制(§4) ======================================

void Widget::paint(PaintContext& Context) const
{
    // 参考语义: 帧内绘制路径消费 paint 族失效(保留模式).
    const bool NeedsRepaint = isInvalidated(PaintInvalidationReasons);
    consumeInvalidation(EInvalidationReason::Paint | EInvalidationReason::Visibility |
                        EInvalidationReason::ChildOrder | EInvalidationReason::Clipping |
                        EInvalidationReason::hitTest | EInvalidationReason::Style);
    if (!isVisible())
    {
        return;
    }

    const Transform WrapperTransform =
        WidgetGeometry::computeRenderTransform(Bounds, RenderTransform);
    const bool ClipsSelf = shouldClipSelf();

    // 局部重绘(评审 P2-9/P0-1): 自身绘制以分段缓存记录/重发射(局部空间 →
    // 按当前含祖先与自身 wrapper 的变换/透明度烘焙恰好一次); 子级始终继续
    // 遍历, 各自决定脏/缓存.
    if (NeedsRepaint)
    {
        Context.beginSegment();   // 顶点/裁剪以局部空间记录(评审 P0-1)
    }
    Context.pushTransform(WrapperTransform);
    if (NeedsRepaint)
    {
        // 分段缓存的记录空间 = wrapper 局部空间(此后 onPaint 内部 pushTransform
        // 作为相对偏移进入缓存, 见 PaintContext::markSegmentWrapperPushed).
        Context.markSegmentWrapperPushed();
    }
    if (ClipsSelf)
    {
        try
        {
            Context.pushClip({0, 0, Bounds.W, Bounds.H}, EnableOuterRender);
        }
        catch (...)
        {
            Context.popTransform();
            throw;
        }
    }
    try
    {
        Context.pushOpacity(Opacity);
    }
    catch (...)
    {
        if (ClipsSelf)
        {
            Context.popClip();
        }
        Context.popTransform();
        throw;
    }
    try
    {
        if (NeedsRepaint)
        {
            onPaint(Context);
        }
        else if (PaintCache.Valid)
        {
            Context.appendCachedSegment(PaintCache);
        }
    }
    catch (...)
    {
        Context.popOpacity();
        if (ClipsSelf)
        {
            Context.popClip();
        }
        Context.popTransform();
        throw;
    }
    // 自身分段在此收口 —— 子级绘制不属于本控件分段(否则子级 beginSegment 会
    // 清空父级分段, 形成"带子级的控件自身缓存恒为空"的 bug: 按钮背景从第 2
    // 帧起消失, 而叶子控件正常).
    if (NeedsRepaint)
    {
        Context.endSegment(PaintCache);
    }
    try
    {
        paintChildren(Context);
    }
    catch (...)
    {
        Context.popOpacity();
        if (ClipsSelf)
        {
            Context.popClip();
        }
        Context.popTransform();
        throw;
    }
    Context.popOpacity();
    if (ClipsSelf)
    {
        Context.popClip();
    }
    Context.popTransform();
}

void Widget::onPaint(PaintContext&) const
{
}

void Widget::invalidateTextures()
{
    // 评审 P1-1: 设备丢失/渲染器重建的纹理失效通路 —— 先自身, 再递归子级
    // (通用遍历去 RTTI: childAt; 容器与叶子各有终实现).
    onInvalidateTextures();
    for (size_t Index = 0; Index < getChildCount(); ++Index)
    {
        if (Widget* Child = getChildAt(Index))
        {
            Child->invalidateTextures();
        }
    }
}

// ============================ 命中测试(§5.2) =================================

bool Widget::containsPoint(Point Position) const noexcept
{
    return Position.x() >= Bounds.X && Position.y() >= Bounds.Y &&
           Position.x() < Bounds.X + Bounds.W && Position.y() < Bounds.Y + Bounds.H;
}

Widget const* Widget::hitTest(Point Position) const
{
    if (!isVisible())
    {
        return nullptr;
    }
    // 渲染变换只影响渲染与命中(§2.1/§4.4 同源): 父坐标 → 局部坐标.
    const Transform localToParent =
        WidgetGeometry::computeRenderTransform(Bounds, RenderTransform);
    const Point Local = WidgetGeometry::invert(localToParent).transformPoint(Position);
    // 自身矩形裁剪(局部坐标半开区间, 评审 P2-4 统一判定).
    if (!containsLocalPoint(Local))
    {
        return nullptr;
    }
    if (Widget const* ChildHit = hitTestChildren(Local))
    {
        return ChildHit;
    }
    // B5: 不可见已在上方判定; AcceptEvents 为假时穿透(参考语义).
    if (!AcceptEvents)
    {
        return nullptr;
    }
    return this;
}

Widget* Widget::hitTest(Point Position)
{
    return const_cast<Widget*>(std::as_const(*this).hitTest(Position));
}

Point Widget::localizePoint(Point Position) const noexcept
{
    // 沿祖先链累乘局部->父变换, 再求逆(§4.3, 参考实现原样).
    Transform ToRoot{};
    for (Widget const* Current = this; Current;)
    {
        ToRoot = WidgetGeometry::computeRenderTransform(Current->Bounds, Current->RenderTransform)
                     .compose(ToRoot);
        Slot const* CurrentSlot = Current->slot();
        Current = CurrentSlot ? CurrentSlot->parent() : nullptr;
    }
    return WidgetGeometry::invert(ToRoot).transformPoint(Position);
}

bool Widget::isAttachedTo(Widget const* Root) const noexcept
{
    for (Widget const* W = this; W; W = W->parent())
    {
        if (W == Root)
        {
            return true;
        }
    }
    return false;
}

// ============================ 结构变更通知 ===================================

void Widget::notifyTreeStructureChanged() noexcept
{
    Widget* Top = this;
    while (Top->parent())
    {
        Top = Top->parent();
    }
    Top->onTreeStructureChanged();
}

void Widget::notifyChildDetached(Widget const* Child) noexcept
{
    Widget* Top = this;
    while (Top->parent())
    {
        Top = Top->parent();
    }
    Top->onChildDetached(Child);
}

// ============================ 按 id 查找(评审 P2-7 通用遍历) ===================

Widget* Widget::findById(StringId WidgetId) noexcept
{
    if (!WidgetId.isValid())
    {
        return nullptr;
    }
    if (Id == WidgetId)
    {
        return this;
    }
    for (size_t I = 0, N = getChildCount(); I < N; ++I)
    {
        if (Widget* Child = getChildAt(I))
        {
            if (Widget* Found = Child->findById(WidgetId))
            {
                return Found;
            }
        }
    }
    return nullptr;
}

Widget const* Widget::findById(StringId WidgetId) const noexcept
{
    if (!WidgetId.isValid())
    {
        return nullptr;
    }
    if (Id == WidgetId)
    {
        return this;
    }
    for (size_t I = 0, N = getChildCount(); I < N; ++I)
    {
        if (Widget const* Child = getChildAt(I))
        {
            if (Widget const* Found = Child->findById(WidgetId))
            {
                return Found;
            }
        }
    }
    return nullptr;
}

// ============================ 输入钩子默认实现 =================================

EventReply Widget::onPointerDown(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerUp(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerClicked(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerMoved(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerEnter(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerLeave(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onPointerWheel(UIPointerEvent const&, Point)
{
    return EventReplyUnhandled;
}
EventReply Widget::onkeydown(UIKeyEvent const&)
{
    return EventReplyUnhandled;
}
EventReply Widget::onkeyup(UIKeyEvent const&)
{
    return EventReplyUnhandled;
}

// ============================ ContentWidget ==================================

LeafSlot& ContentWidget::addSlotImpl(std::unique_ptr<Widget> Child)
{
    validateattach(*this, Child.get());
    auto NewSlot = std::make_unique<LeafSlot>(*this, std::move(Child));
    NewSlot->setLayoutEnabled(true);
    ChildSlot = std::move(NewSlot);
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
    return *ChildSlot;
}

void ContentWidget::setChildImpl(std::unique_ptr<Widget> Child)
{
    validateattach(*this, Child.get());
    if (!Child)
    {
        ChildSlot.reset();
        invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
        notifyTreeStructureChanged();
        return;
    }
    auto NewSlot = std::make_unique<LeafSlot>(*this, std::move(Child));
    ChildSlot = std::move(NewSlot);
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
}

DetachedWidget ContentWidget::takeChild() noexcept
{
    if (!ChildSlot)
    {
        return DetachedWidget{};
    }
    auto Result = ChildSlot->takeChild();
    ChildSlot.reset();
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
    return Result;
}

Vec2f ContentWidget::onMeasure(MeasureConstraints Constraints) const
{
    if (!ChildSlot)
    {
        return {};
    }
    return ChildSlot->measure(Constraints);
}

void ContentWidget::paintChildren(PaintContext& Context) const
{
    if (Widget const* Child = child())
    {
        Child->paint(Context);
    }
}

void ContentWidget::arrangeChildren(Rect Content)
{
    if (ChildSlot)
    {
        ChildSlot->arrange(Content);
    }
}

Widget const* ContentWidget::hitTestChildren(Point Position) const
{
    Widget const* Child = child();
    if (!Child)
    {
        return nullptr;
    }
    // 轴对齐快剔除仅对单位变换成立(§4.4 同源); 门槛用子控件自身矩形
    // (输入已是父局部坐标; 子控件矩形即其在该坐标系的外接盒).
    if (!Child->isEnableOuterRender() && Child->renderTransform().isIdentity() &&
        !Child->containsPoint(Position))
    {
        return nullptr;
    }
    return Child->hitTest(Position);
}

// ============================ PanelWidget ====================================

std::unique_ptr<PanelSlot> PanelWidget::createSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<PanelSlot>(*this, std::move(Child));
}

PanelSlot& PanelWidget::addSlotImpl(std::unique_ptr<Widget> Child)
{
    validateattach(*this, Child.get());
    auto NewSlot = createSlot(std::move(Child));
    Slots.push_back(std::move(NewSlot));
    ZOrderDirty = true;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
    return *Slots.back();
}

Widget& PanelWidget::addChildImpl(std::unique_ptr<Widget> Child)
{
    return *addSlotImpl(std::move(Child)).child();
}

size_t PanelWidget::getChildCount() const noexcept
{
    return static_cast<size_t>(std::count_if(Slots.begin(), Slots.end(),
        [](auto const& ChildSlot) { return ChildSlot->child() != nullptr; }));
}

size_t PanelWidget::childSlotIndex(size_t Index) const
{
    for (size_t SlotIndex = 0; SlotIndex < Slots.size(); ++SlotIndex)
    {
        if (Slots[SlotIndex]->child())
        {
            if (Index == 0)
            {
                return SlotIndex;
            }
            --Index;
        }
    }
    throwOutOfRange("Invalid widget child index");
}

Widget& PanelWidget::child(size_t Index)
{
    return *Slots[childSlotIndex(Index)]->child();
}

Widget const& PanelWidget::child(size_t Index) const
{
    return *Slots[childSlotIndex(Index)]->child();
}

PanelSlot& PanelWidget::childSlot(size_t Index)
{
    return *Slots[childSlotIndex(Index)];
}

PanelSlot const& PanelWidget::childSlot(size_t Index) const
{
    return *Slots[childSlotIndex(Index)];
}

PanelSlot& PanelWidget::slot(size_t Index)
{
    if (Index >= Slots.size())
    {
        throwOutOfRange("Invalid widget slot index");
    }
    return *Slots[Index];
}

PanelSlot const& PanelWidget::slot(size_t Index) const
{
    if (Index >= Slots.size())
    {
        throwOutOfRange("Invalid widget slot index");
    }
    return *Slots[Index];
}

PanelSlot* PanelWidget::slotForChild(Widget const& Child) noexcept
{
    for (auto const& ChildSlot : Slots)
    {
        if (ChildSlot->child() == &Child)
        {
            return ChildSlot.get();
        }
    }
    return nullptr;
}

PanelSlot const* PanelWidget::slotForChild(Widget const& Child) const noexcept
{
    for (auto const& ChildSlot : Slots)
    {
        if (ChildSlot->child() == &Child)
        {
            return ChildSlot.get();
        }
    }
    return nullptr;
}

Widget* PanelWidget::getChildAt(size_t Index) noexcept
{
    size_t Seen = 0;
    for (auto const& ChildSlot : Slots)
    {
        if (Widget* Child = ChildSlot->child())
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

Widget const* PanelWidget::getChildAt(size_t Index) const noexcept
{
    size_t Seen = 0;
    for (auto const& ChildSlot : Slots)
    {
        if (Widget const* Child = ChildSlot->child())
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

DetachedWidget PanelWidget::takeChild(size_t Index)
{
    const size_t SlotIndex = childSlotIndex(Index);
    auto Result = Slots[SlotIndex]->takeChild();
    Slots.erase(Slots.begin() + static_cast<std::ptrdiff_t>(SlotIndex));
    ZOrderDirty = true;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
    return Result;
}

void PanelWidget::removeSlot(size_t Index)
{
    if (Index >= Slots.size())
    {
        throwOutOfRange("Invalid widget slot index");
    }
    Slots.erase(Slots.begin() + static_cast<std::ptrdiff_t>(Index));
    ZOrderDirty = true;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::ChildOrder);
    notifyTreeStructureChanged();
}

void PanelWidget::clearChildren()
{
    while (!Slots.empty())
    {
        removeSlot(0);
    }
}

Vec2f PanelWidget::onMeasure(MeasureConstraints Constraints) const
{
    Vec2f Desired{};
    for (auto const& ChildSlot : Slots)
    {
        Widget const* Child = ChildSlot->child();
        if (!Child || Child->visibility() == EVisibility::Collapsed)
        {
            continue;   // Collapsed 不参与布局(§2.1)
        }
        const Vec2f ChildDesired = ChildSlot->measure(Constraints);
        Desired.x() = std::max(Desired.x(), ChildDesired.x());
        Desired.y() = std::max(Desired.y(), ChildDesired.y());
    }
    return Desired;
}

void PanelWidget::ensureZOrder() const
{
    // Z 序缓存: 仅在 ChildOrder 失效(含子槽 Z 序变更经失效上传)时重建(§4.4).
    if (!ZOrderDirty && !isInvalidated(EInvalidationReason::ChildOrder))
    {
        return;
    }
    ZOrder.resize(Slots.size());
    std::iota(ZOrder.begin(), ZOrder.end(), size_t{0});
    std::sort(ZOrder.begin(), ZOrder.end(), [this](size_t Left, size_t Right) {
        const int ZLeft = Slots[Left]->zOrder();
        const int ZRight = Slots[Right]->zOrder();
        return ZLeft != ZRight ? ZLeft < ZRight : Left < Right;   // 平 Z 按添加顺序
    });
    ZOrderDirty = false;
}

void PanelWidget::paintChildren(PaintContext& Context) const
{
    ensureZOrder();
    for (size_t Index : ZOrder)   // 升序: 值小的在下层先画
    {
        if (Widget const* Child = Slots[Index]->child())
        {
            Child->paint(Context);
        }
    }
}

void PanelWidget::arrangeChildren(Rect Content)
{
    for (auto const& ChildSlot : Slots)
    {
        ChildSlot->arrange(Content);
    }
}

Widget const* PanelWidget::hitTestChildren(Point Position) const
{
    ensureZOrder();
    for (auto It = ZOrder.rbegin(); It != ZOrder.rend(); ++It)   // 降序: 值大的在上层先命中
    {
        Widget const* Child = Slots[*It]->child();
        if (!Child)
        {
            continue;
        }
        // 轴对齐快剔除仅对单位变换成立(§4.4 同源); 门槛用子控件自身矩形
        // (输入已是父局部坐标; 子控件矩形即其在该坐标系的外接盒).
        if (!Child->isEnableOuterRender() && Child->renderTransform().isIdentity() &&
            !Child->containsPoint(Position))
        {
            continue;
        }
        if (Widget const* Hit = Child->hitTest(Position))
        {
            return Hit;
        }
    }
    return nullptr;
}

} // namespace caelum::ui
