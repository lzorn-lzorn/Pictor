// Dispatcher.cpp — 路由状态机实现(§5.2–5.8).
//
// 状态机语义(逐条对应设计文档 §5.3/§5.4/§5.5):
//   Down: 命中(模态感知) → 无目标清焦点/屏障 → 可聚焦按下即聚焦 →
//         记录 Capture=Source=Target → 悬停钉住 → 目标+冒泡
//   Up:   捕获者优先(拖出复位按压态) → 同目标补 Clicked → 清状态 → 重建悬停
//   Move: 捕获期只给捕获者(悬停钉住, 无 Enter/Leave 风暴) + 拖拽阈值判定;
//         否则悬停链 diff + 目标派发(不冒泡) + 光标形状
//   Wheel: 悬停目标 + 冒泡(滚轮链式落点)
//   Key:  焦点链上文本处理器先声明 Tab(P1-3 修复) → Tab 导航 → 焦点目标+冒泡
//         → 未消费交动作表扩展点
//   Text:  冒泡找 ITextInputHandler(§5.7)
// 评审修复: P0-1 派发深度守卫(延迟销毁)/ P1-3 Tab 顺序 / P2-4 命中缓存 /
// P3 状态位顺序与合成事件透传/线程禁锢断言.

#include <caelum/Dispatcher.hpp>

#include <caelum/Error.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <algorithm>
#include <cstdio>

namespace caelum::ui {

namespace {

// 拖拽判定阈值(设计 §5.3: 默认 4 DIP).
constexpr float kDragThreshold = 4.0f;
constexpr float kDragThresholdSq = kDragThreshold * kDragThreshold;

} // namespace

// ============================ FocusManager ===================================

void FocusManager::RequestFocus(Widget* W)
{
    if (Focused_ == W)
    {
        return;
    }
    if (Focused_)
    {
        Focused_->OnFocusLost();   // 失焦复位按压态(与按钮状态机兼容, §5.4)
        Focused_->SetStateBits(EWidgetState::Focused, false);
    }
    Focused_ = W;
    if (W)
    {
        // 评审 P3: 状态位先于回调, OnFocusGained 内查询 IsFocused() 得新值.
        W->SetStateBits(EWidgetState::Focused, true);
        W->OnFocusGained();
    }
}

void FocusManager::Clear()
{
    RequestFocus(nullptr);
}

void FocusManager::RebuildChain(Widget* Scope)
{
    Chain_.clear();
    if (!Scope)
    {
        return;
    }
    // 树序 preorder 收集 isFocusable(); 通用子遍历(评审 P2-6 去 RTTI);
    // 复用缓冲(人速 O(n) 可接受, §5.4).
    std::vector<Widget*> Stack;
    Stack.push_back(Scope);
    while (!Stack.empty())
    {
        Widget* W = Stack.back();
        Stack.pop_back();
        if (W->IsFocusable() && W->IsEffectivelyEnabled() && W->IsVisible())
        {
            Chain_.push_back(W);
        }
        for (std::size_t I = W->GetChildCount(); I > 0; --I)
        {
            if (Widget* Child = W->GetChildAt(I - 1))
            {
                Stack.push_back(Child);
            }
        }
    }
}

bool FocusManager::Advance(Widget* Scope, bool Backward)
{
    RebuildChain(Scope);
    if (Chain_.empty())
    {
        return false;
    }
    auto It = std::find(Chain_.begin(), Chain_.end(), Focused_);
    if (It == Chain_.end())
    {
        // 当前焦点不在链内(模态 push 等): 前进取链首, 后退取链尾(§5.5).
        RequestFocus(Chain_[Backward ? Chain_.size() - 1 : 0]);
        return true;
    }
    const std::size_t N = Chain_.size();
    std::size_t Index = static_cast<std::size_t>(It - Chain_.begin());
    Index = Backward ? (Index + N - 1) % N : (Index + 1) % N;
    RequestFocus(Chain_[Index]);
    return true;
}

void FocusManager::Validate(Widget const* Root) noexcept
{
    if (Focused_ && !Focused_->IsAttachedTo(Root))
    {
        Focused_ = nullptr;
    }
}

// ============================ ModalStack =====================================

void ModalStack::Push(Widget* Root, EModalDismiss Dismiss, Delegate<void()> BarrierClick)
{
    if (!Root)
    {
        ThrowInvalidArgument("Cannot push a null modal root");
    }
    Entry Entry_;
    Entry_.Root = Root;
    Entry_.Dismiss = Dismiss;
    Entry_.SavedFocus = nullptr;
    Entry_.BarrierClick = std::move(BarrierClick);
    OnFocusSave(&Entry_.SavedFocus);   // 保存当前焦点
    Stack_.push_back(std::move(Entry_));
    OnFocusFirst(Root);                // 聚焦栈顶首可聚焦(§5.5)
    Root->Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
}

void ModalStack::Pop()
{
    if (Stack_.empty())
    {
        return;
    }
    Widget* Saved = Stack_.back().SavedFocus;
    Stack_.pop_back();
    if (Saved)
    {
        OnFocusRestore(Saved);
    }
    else if (Widget* Top = this->Top())
    {
        OnFocusFirst(Top);   // 回到下一层模态
    }
    if (!Stack_.empty())
    {
        Stack_.back().Root->Invalidate(EInvalidationReason::Paint | EInvalidationReason::HitTest);
    }
}

Widget* ModalStack::Top() const noexcept
{
    return Stack_.empty() ? nullptr : Stack_.back().Root;
}

void ModalStack::NotifyBarrierClick()
{
    if (Stack_.empty())
    {
        return;
    }
    Entry& Top_ = Stack_.back();
    if (Top_.Dismiss != EModalDismiss::OnBarrierClick)
    {
        return;
    }
    // 评审 P1-2 修复: 先把回调移出栈再调用 —— 回调内 Pop(销毁自身 Entry)
    // 不再触碰已销毁对象.
    Delegate<void()> Callback = std::move(Top_.BarrierClick);
    if (!Callback.Empty())
    {
        Callback();
    }
}

void ModalStack::Validate(Widget const* Root) noexcept
{
    for (Entry& E : Stack_)
    {
        if (E.Root && !E.Root->IsAttachedTo(Root))
        {
            E.Root = nullptr;
        }
        if (E.SavedFocus && !E.SavedFocus->IsAttachedTo(Root))
        {
            E.SavedFocus = nullptr;
        }
    }
    // 剔除断链的栈顶(惰性; 全部事件入口经 GuardCachedPointers 触发).
    while (!Stack_.empty() && Stack_.back().Root == nullptr)
    {
        Stack_.pop_back();
    }
}

// ============================ Dispatcher =====================================

Dispatcher::Dispatcher(Widget& Root) : Root_(Root)
{
    // 焦点保存/恢复/首聚焦接线(ModalStack → FocusManager).
    Modals_.OnFocusSave.Subscribe<Dispatcher, &Dispatcher::OnModalFocusSave>(this);
    Modals_.OnFocusRestore.Subscribe<Dispatcher, &Dispatcher::OnModalFocusRestore>(this);
    Modals_.OnFocusFirst.Subscribe<Dispatcher, &Dispatcher::OnModalFocusFirst>(this);
}

void Dispatcher::AssertOwnerThread() const noexcept
{
    CAELUM_ASSERT(OwnerThread_ == std::this_thread::get_id(), "UI 线程禁锢契约(§15.3)");
}

void Dispatcher::SetPointerCapture(Widget& W)
{
    Primary_.Capture = &W;
}

// ---- 焦点与模态栈的接线(成员函数, 供 Delegate 成员指针订阅) ----
void Dispatcher::OnModalFocusSave(Widget** Out)
{
    *Out = Focus_.GetFocused();
}

void Dispatcher::OnModalFocusRestore(Widget* W)
{
    Focus_.RequestFocus(W);
}

void Dispatcher::OnModalFocusFirst(Widget* Scope)
{
    Focus_.Advance(Scope, /*Backward*/ false);   // 空链前进失败即无副作用
}

void Dispatcher::ReleasePointerCapture(Widget const& W)
{
    if (Primary_.Capture == &W)
    {
        Primary_.Capture = nullptr;
    }
}

void Dispatcher::NotifyWidgetDetached(Widget const* W) noexcept
{
    // 子树语义: 缓存的悬停/捕获/按下/焦点若指向 W 或其任一后代, 一并清空
    // (整棵子树脱离时后代随后销毁, 任何指向后代节点的缓存都不可再解引用, §5.2).
    auto InSubtree = [&](Widget const* P) noexcept {
        return P && (P == W || P->IsAttachedTo(W));
    };
    if (InSubtree(Hover_))
    {
        Hover_ = nullptr;
    }
    if (InSubtree(Primary_.Capture))
    {
        Primary_.Capture = nullptr;
    }
    if (InSubtree(Primary_.Source))
    {
        Primary_.Source = nullptr;
    }
    if (InSubtree(HitCache_))
    {
        HitCache_ = nullptr;
        HitCacheValid_ = false;
    }
    if (Widget* F = Focus_.GetFocused(); InSubtree(F))
    {
        Focus_.Clear();
    }
    Modals_.Validate(&Root_);
    TreeDirty_ = true;
}

void Dispatcher::NotifyWindowFocus(bool HasFocus)
{
    Focus_.NotifyWindowFocus(HasFocus);
    if (!HasFocus)
    {
        ClearHover();   // 窗口失焦清悬停链(§5.4)
        ClearPress();
    }
}

void Dispatcher::ClearHover()
{
    UiPointerEvent E;
    E.Action = EPointerAction::Move;
    E.X = LastPointerPos_.X;
    E.Y = LastPointerPos_.Y;
    E.Sequence = LastSequence_;
    E.FrameId = LastFrameId_;
    UpdateHover(nullptr, E);
}

// ---- 悬空防护(§5.2): 树结构变更后的事件入口惰性校验, 稳态零成本 ----
void Dispatcher::GuardCachedPointers()
{
    if (!TreeDirty_)
    {
        return;
    }
    auto Validate_ = [this](Widget*& P) noexcept {
        if (P && !P->IsAttachedTo(&Root_))
        {
            P = nullptr;
        }
    };
    Validate_(Hover_);
    Validate_(Primary_.Capture);
    Validate_(Primary_.Source);
    Focus_.Validate(&Root_);
    Modals_.Validate(&Root_);
    if (HitCache_ && !HitCache_->IsAttachedTo(&Root_))
    {
        HitCache_ = nullptr;
        HitCacheValid_ = false;
    }
    TreeDirty_ = false;
}

Widget* Dispatcher::HitTest(Point P)
{
    // 命中缓存: 上次命中目标仍含点且仍挂树 → 复用; 否则全树遍历(§15.1).
    // 评审 P2-4 修复: 缓存判定用局部坐标(自身矩形 [0,W)x[0,H)), 与
    // LocalizePoint 的坐标空间一致 —— 原实现误用父空间 ContainsPoint,
    // 非零原点控件的缓存恒不命中.
    if (HitCacheValid_ && HitCache_ && HitCache_->IsAttachedTo(&Root_))
    {
        const Point Local = HitCache_->LocalizePoint(P);
        if (HitCache_->IsVisible() && HitCache_->IsAcceptEvents() &&
            HitCache_->ContainsLocalPoint(Local))
        {
            return HitCache_;
        }
    }
    ++FullHitTestCount_;
    Widget* Scope = Modals_.Top();
    Widget* Hit = (Scope ? Scope : &Root_)->HitTest(P);
    HitCache_ = Hit;
    HitCachePos_ = P;
    HitCacheValid_ = true;
    return Hit;
}

// ---- 悬停链 diff(固定缓冲零分配; Enter 浅→深, Leave 深→浅, §5.2) ----
void Dispatcher::UpdateHover(Widget* NewTarget, UiPointerEvent const& SourceEvent)
{
    std::array<Widget*, kMaxUiDepth> Old{};
    std::array<Widget*, kMaxUiDepth> New{};
    std::size_t OldN = 0, NewN = 0;
    for (Widget* W = Hover_; W && OldN < kMaxUiDepth; W = W->GetParent())
    {
        Old[OldN++] = W;
    }
    CAELUM_ASSERT(Hover_ == nullptr || OldN < kMaxUiDepth, "Hover chain exceeds kMaxUiDepth");
    for (Widget* W = NewTarget; W && NewN < kMaxUiDepth; W = W->GetParent())
    {
        New[NewN++] = W;
    }
    CAELUM_ASSERT(NewTarget == nullptr || NewN < kMaxUiDepth, "Hover chain exceeds kMaxUiDepth");
    std::reverse(Old.begin(), Old.begin() + static_cast<std::ptrdiff_t>(OldN));
    std::reverse(New.begin(), New.begin() + static_cast<std::ptrdiff_t>(NewN));

    std::size_t Common = 0;
    while (Common < OldN && Common < NewN && Old[Common] == New[Common])
    {
        ++Common;
    }

    UiPointerEvent E;
    E.Action = EPointerAction::Move;
    E.X = SourceEvent.X;
    E.Y = SourceEvent.Y;
    E.Sequence = SourceEvent.Sequence;
    E.FrameId = SourceEvent.FrameId;

    for (std::size_t I = OldN; I > Common; --I)   // Leave 深→浅
    {
        Widget* W = Old[I - 1];
        W->SetStateBits(EWidgetState::Hovered, false);
        W->OnPointerLeave(E, W->LocalizePoint({E.X, E.Y}));
    }
    for (std::size_t I = Common; I < NewN; ++I)   // Enter 浅→深
    {
        Widget* W = New[I];
        W->SetStateBits(EWidgetState::Hovered, true);
        W->OnPointerEnter(E, W->LocalizePoint({E.X, E.Y}));
    }
    Hover_ = NewTarget;
}

void Dispatcher::UpdateCursor(Widget* HoverTarget)
{
    const ECursorShape Shape =
        HoverTarget ? HoverTarget->GetCursorShape() : ECursorShape::Arrow;
    if (Shape == LastCursor_)
    {
        return;
    }
    LastCursor_ = Shape;
    if (!OnCursorChanged.Empty())
    {
        OnCursorChanged(Shape);   // 仅变化时通知平台(§6.3)
    }
}

EventReply Dispatcher::DispatchPointer(Widget* Target, bool Bubble, UiPointerEvent& Event,
                                       EventReply (Widget::*Fn)(UiPointerEvent const&, Point))
{
    if (!Target)
    {
        return EventReplyUnhandled;
    }
    Event.Phase = ERoutePhase::Target;
    EventReply Reply = (Target->*Fn)(Event, Target->LocalizePoint({Event.X, Event.Y}));
    if (Reply.Handled || !Bubble)
    {
        return Reply;
    }
    Event.Phase = ERoutePhase::Bubble;
    for (Widget* P = Target->GetParent(); P; P = P->GetParent())
    {
        if ((P->*Fn)(Event, P->LocalizePoint({Event.X, Event.Y})).Handled)
        {
            return EventReplyHandled;
        }
    }
    return EventReplyUnhandled;
}

EventReply Dispatcher::DispatchKey(Widget* Target, UiKeyEvent const& Event)
{
    if (!Target)
    {
        return EventReplyUnhandled;
    }
    EventReply Reply = Event.Down ? Target->OnKeyDown(Event) : Target->OnKeyUp(Event);
    if (Reply.Handled)
    {
        return Reply;
    }
    for (Widget* P = Target->GetParent(); P; P = P->GetParent())
    {
        EventReply ParentReply = Event.Down ? P->OnKeyDown(Event) : P->OnKeyUp(Event);
        if (ParentReply.Handled)
        {
            return EventReplyHandled;
        }
    }
    return EventReplyUnhandled;
}

void Dispatcher::ProcessPointerEvent(UiPointerEvent Event)
{
    AssertOwnerThread();
    GuardCachedPointers();
    // 派发深度守卫(评审 P0-1): 期间脱离的控件转入根延迟销毁队列.
    WidgetDestroyQueue* Queue = Root_.GetDestroyQueue().get();
    struct DepthGuard
    {
        WidgetDestroyQueue* Q;
        explicit DepthGuard(WidgetDestroyQueue* Queue) : Q(Queue)
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ~DepthGuard()
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    } Guard(Queue);

    LastPointerPos_ = {Event.X, Event.Y};
    LastSequence_ = Event.Sequence;
    LastFrameId_ = Event.FrameId;

    switch (Event.Action)
    {
    case EPointerAction::Down:
        {
            Widget* Target = HitTest({Event.X, Event.Y});
            if (!Target)
            {
                // 点背景: 清焦点(桌面惯例); 模态期间背景点击被屏障吞掉(§5.5).
                Focus_.Clear();
                UpdateHover(nullptr, Event);
                Modals_.NotifyBarrierClick();
                return;
            }
            if (Target->IsFocusable() && Target->IsEffectivelyEnabled())
            {
                Focus_.RequestFocus(Target);   // 按下即聚焦(桌面惯例)
            }
            Primary_ = {Target, Target, {Event.X, Event.Y}, false, Event.Button, Event.Sequence};
            UpdateHover(Target, Event);   // 悬停钉在 Target
            DispatchPointer(Target, /*Bubble*/ true, Event, &Widget::OnPointerDown);
            break;
        }
    case EPointerAction::Up:
        {
            if (!Primary_.Capture)
            {
                return;   // 无按下状态则忽略
            }
            Widget* Current = HitTest({Event.X, Event.Y});
            // 捕获者优先: 拖出控件也能复位按压态(§5.3).
            DispatchPointer(Primary_.Capture, /*Bubble*/ false, Event, &Widget::OnPointerUp);
            if (Current && Current == Primary_.Source)
            {
                // 按下释放同目标 → Clicked(参考语义).
                DispatchPointer(Current, /*Bubble*/ true, Event, &Widget::OnPointerClicked);
            }
            ClearPress();
            // 回调可能重建/移除控件(点击关闭对话框): 重新命中后再重建悬停,
            // 避免悬停指针指向已入延迟销毁队列的控件(评审 P0-1).
            Current = HitTest({Event.X, Event.Y});
            UpdateHover(Current, Event);
            break;
        }
    case EPointerAction::Move:
        {
            if (Primary_.Capture)
            {
                // 捕获期间: Move 只给捕获者(悬停钉住, 无 Enter/Leave 风暴).
                if (!Primary_.DragStarted &&
                    DistanceSquared({Event.X, Event.Y}, Primary_.DownPos) > kDragThresholdSq)
                {
                    Primary_.DragStarted = true;
                    Primary_.Capture->OnDragStarted(
                        {Primary_.DownPos, {Event.X, Event.Y}, Event.Sequence});
                }
                DispatchPointer(Primary_.Capture, /*Bubble*/ false, Event, &Widget::OnPointerMoved);
                return;
            }
            Widget* Target = HitTest({Event.X, Event.Y});
            UpdateHover(Target, Event);
            if (Target)
            {
                // Move 只派发目标, 不冒泡(每帧上千次, §5.3).
                DispatchPointer(Target, /*Bubble*/ false, Event, &Widget::OnPointerMoved);
            }
            UpdateCursor(Target);
            break;
        }
    case EPointerAction::Scroll:
        {
            Widget* Target = HitTest({Event.X, Event.Y});
            if (Target)
            {
                // 悬停目标 + 冒泡(滚轮链式落点: 内层滚到底, 外层继续).
                DispatchPointer(Target, /*Bubble*/ true, Event, &Widget::OnPointerWheel);
            }
            break;
        }
    }
}

void Dispatcher::ProcessKeyEvent(UiKeyEvent Event)
{
    AssertOwnerThread();
    GuardCachedPointers();
    WidgetDestroyQueue* Queue = Root_.GetDestroyQueue().get();
    struct DepthGuard
    {
        WidgetDestroyQueue* Q;
        explicit DepthGuard(WidgetDestroyQueue* Queue) : Q(Queue)
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ~DepthGuard()
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    } Guard(Queue);

    // 窗口失焦: 键盘不派发(§5.4), 焦点对象保留.
    if (!Focus_.IsWindowFocused())
    {
        return;
    }

    // Tab: 焦点链上最近的文本处理器先声明(评审 P1-3 修复, §5.4 规格);
    // 否则才走焦点导航(模态陷阱在栈顶).
    if (Event.Down && Event.Key == EKey::Tab)
    {
        for (Widget* W = Focus_.GetFocused(); W; W = W->GetParent())
        {
            if (auto* Text = W->AsTextInputHandler())
            {
                if (Text->WantsKeyForText(Event))
                {
                    DispatchKey(Focus_.GetFocused(), Event);   // 编辑器吃掉 Tab
                    return;
                }
                break;   // 最近的处理器不让路 → 焦点导航(§5.4)
            }
        }
        Widget* Scope = Modals_.Top();
        if (!Scope)
        {
            Scope = &Root_;
        }
        Focus_.Advance(Scope, HasModifier(Event.Modifiers, EKeyModifier::Shift));
        return;
    }

    Widget* F = Focus_.GetFocused();
    if (F)
    {
        if (auto* Text = F->AsTextInputHandler(); Text && Text->WantsKeyForText(Event))
        {
            // 编辑器声明吃掉其它按键(§5.4/§5.7).
            DispatchKey(F, Event);
            return;
        }
        if (DispatchKey(F, Event).Handled)
        {
            return;
        }
    }
    if (Event.Down && !OnUnhandledKey.Empty())
    {
        OnUnhandledKey(Event);   // 未消费按键 → 动作表(§5.6)
    }
}

void Dispatcher::ProcessTextEvent(UiTextEvent Event)
{
    AssertOwnerThread();
    GuardCachedPointers();
    WidgetDestroyQueue* Queue = Root_.GetDestroyQueue().get();
    struct DepthGuard
    {
        WidgetDestroyQueue* Q;
        explicit DepthGuard(WidgetDestroyQueue* Queue) : Q(Queue)
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ~DepthGuard()
        {
            if (Q)
            {
                Q->DispatchingDepth.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    } Guard(Queue);

    if (!Focus_.IsWindowFocused())
    {
        return;
    }
    // 冒泡找第一个 ITextInputHandler(§5.7).
    for (Widget* W = Focus_.GetFocused(); W; W = W->GetParent())
    {
        if (auto* Handler = W->AsTextInputHandler())
        {
            Handler->HandleTextEvent(Event);
            return;
        }
    }
}

} // namespace caelum::ui
