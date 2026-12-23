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
#include <caelum/UIHandlerRegistry.hpp>

#include <caelum/impl/DestroyQueue.hpp>

#include <algorithm>
#include <cstdio>

namespace caelum::ui {

namespace {

// 拖拽判定阈值(设计 §5.3: 默认 4 DIP).
constexpr float DragThreshold = 4.0f;
constexpr float DragThresholdSq = DragThreshold * DragThreshold;

} // namespace

// ============================ FocusManager ===================================

void FocusManager::requestFocus(Widget* W)
{
    if (Focused == W)
    {
        return;
    }
    if (Focused)
    {
        Focused->onFocusLost();   // 失焦复位按压态(与按钮状态机兼容, §5.4)
        Focused->setStateBits(EWidgetState::Focused, false);
        // JSON 事件处理器(补充方案 §2.3; 焦点事件无位置语义, 局部点取原点).
        invokeWidgetHandler(*Focused, EWidgetEvent::Blur, Point{});
    }
    Focused = W;
    if (W)
    {
        // 评审 P3: 状态位先于回调, onFocusGained 内查询 isFocused() 得新值.
        W->setStateBits(EWidgetState::Focused, true);
        W->onFocusGained();
        invokeWidgetHandler(*W, EWidgetEvent::Focus, Point{});
    }
}

void FocusManager::clear()
{
    requestFocus(nullptr);
}

void FocusManager::rebuildChain(Widget* Scope)
{
    Chain.clear();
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
        if (W->isFocusable() && W->isEffectivelyEnabled() && W->isVisible())
        {
            Chain.push_back(W);
        }
        for (size_t I = W->getChildCount(); I > 0; --I)
        {
            if (Widget* Child = W->getChildAt(I - 1))
            {
                Stack.push_back(Child);
            }
        }
    }
    // tab-order(规格公共属性): 显式值按升序优先, 0 = 按树序自动(稳定排序
    // 保持 preorder 相对序; 人速冷路径).
    std::stable_sort(Chain.begin(), Chain.end(), [](Widget const* L, Widget const* R) {
        int32_t const LTab = L->tabOrder();
        int32_t const RTab = R->tabOrder();
        bool const LExplicit = LTab != 0;
        bool const RExplicit = RTab != 0;
        if (LExplicit && RExplicit)
        {
            return LTab < RTab;
        }
        if (LExplicit != RExplicit)
        {
            return LExplicit;   // 显式者排在自动(0)之前
        }
        return false;   // 均为 0: 保持树序
    });
}

bool FocusManager::advance(Widget* Scope, bool Backward)
{
    rebuildChain(Scope);
    if (Chain.empty())
    {
        return false;
    }
    auto It = std::find(Chain.begin(), Chain.end(), Focused);
    if (It == Chain.end())
    {
        // 当前焦点不在链内(模态 push 等): 前进取链首, 后退取链尾(§5.5).
        requestFocus(Chain[Backward ? Chain.size() - 1 : 0]);
        return true;
    }
    const size_t N = Chain.size();
    size_t Index = static_cast<size_t>(It - Chain.begin());
    Index = Backward ? (Index + N - 1) % N : (Index + 1) % N;
    requestFocus(Chain[Index]);
    return true;
}

void FocusManager::validate(Widget const* Root) noexcept
{
    if (Focused && !Focused->isAttachedTo(Root))
    {
        Focused = nullptr;
    }
}

// ============================ ModalStack =====================================

void ModalStack::Push(Widget* Root, EModalDismiss Dismiss, Delegate<void()> BarrierClick)
{
    if (!Root)
    {
        throwInvalidArgument("Cannot push a null modal root");
    }
    Entry Entry;
    Entry.Root = Root;
    Entry.Dismiss = Dismiss;
    Entry.SavedFocus = nullptr;
    Entry.BarrierClick = std::move(BarrierClick);
    OnFocusSave(&Entry.SavedFocus);   // 保存当前焦点
    Stack.push_back(std::move(Entry));
    OnFocusFirst(Root);                // 聚焦栈顶首可聚焦(§5.5)
    Root->invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

void ModalStack::Pop()
{
    if (Stack.empty())
    {
        return;
    }
    Widget* Saved = Stack.back().SavedFocus;
    Stack.pop_back();
    if (Saved)
    {
        OnFocusRestore(Saved);
    }
    else if (Widget* Top = this->top())
    {
        OnFocusFirst(Top);   // 回到下一层模态
    }
    if (!Stack.empty())
    {
        Stack.back().Root->invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
    }
}

Widget* ModalStack::top() const noexcept
{
    return Stack.empty() ? nullptr : Stack.back().Root;
}

void ModalStack::notifyBarrierClick()
{
    if (Stack.empty())
    {
        return;
    }
    Entry& top_ = Stack.back();
    if (top_.Dismiss != EModalDismiss::OnBarrierClick)
    {
        return;
    }
    // 评审 P1-2 修复: 先把回调移出栈再调用 —— 回调内 Pop(销毁自身 Entry)
    // 不再触碰已销毁对象.
    Delegate<void()> Callback = std::move(top_.BarrierClick);
    if (!Callback.isEmpty())
    {
        Callback();
    }
}

void ModalStack::validate(Widget const* Root) noexcept
{
    for (Entry& E : Stack)
    {
        if (E.Root && !E.Root->isAttachedTo(Root))
        {
            E.Root = nullptr;
        }
        if (E.SavedFocus && !E.SavedFocus->isAttachedTo(Root))
        {
            E.SavedFocus = nullptr;
        }
    }
    // 剔除断链的栈顶(惰性; 全部事件入口经 guardCachedPointers 触发).
    while (!Stack.empty() && Stack.back().Root == nullptr)
    {
        Stack.pop_back();
    }
}

// ============================ Dispatcher =====================================

Dispatcher::Dispatcher(Widget& Root) : Root(Root)
{
    // 焦点保存/恢复/首聚焦接线(ModalStack → FocusManager).
    Modals.OnFocusSave.subscribe<Dispatcher, &Dispatcher::onModalFocusSave>(this);
    Modals.OnFocusRestore.subscribe<Dispatcher, &Dispatcher::onModalFocusRestore>(this);
    Modals.OnFocusFirst.subscribe<Dispatcher, &Dispatcher::onModalFocusFirst>(this);
}

void Dispatcher::assertOwnerThread() const noexcept
{
    CAELUM_ASSERT(OwnerThread == std::this_thread::get_id(), "UI 线程禁锢契约(§15.3)");
}

void Dispatcher::setPointerCapture(Widget& W)
{
    Primary.Capture = &W;
}

// ---- 焦点与模态栈的接线(成员函数, 供 Delegate 成员指针订阅) ----
void Dispatcher::onModalFocusSave(Widget** Out)
{
    *Out = Focus.focused();
}

void Dispatcher::onModalFocusRestore(Widget* W)
{
    Focus.requestFocus(W);
}

void Dispatcher::onModalFocusFirst(Widget* Scope)
{
    Focus.advance(Scope, /*Backward*/ false);   // 空链前进失败即无副作用
}

void Dispatcher::releasePointerCapture(Widget const& W)
{
    if (Primary.Capture == &W)
    {
        Primary.Capture = nullptr;
    }
}

void Dispatcher::notifyWidgetDetached(Widget const* W) noexcept
{
    // 子树语义: 缓存的悬停/捕获/按下/焦点若指向 W 或其任一后代, 一并清空
    // (整棵子树脱离时后代随后销毁, 任何指向后代节点的缓存都不可再解引用, §5.2).
    auto InSubtree = [&](Widget const* P) noexcept {
        return P && (P == W || P->isAttachedTo(W));
    };
    if (InSubtree(Hover))
    {
        Hover = nullptr;
    }
    if (InSubtree(Primary.Capture))
    {
        Primary.Capture = nullptr;
    }
    if (InSubtree(Primary.Source))
    {
        Primary.Source = nullptr;
    }
    if (InSubtree(HitCache))
    {
        HitCache = nullptr;
        HitCacheisValid = false;
    }
    if (Widget* F = Focus.focused(); InSubtree(F))
    {
        Focus.clear();
    }
    Modals.validate(&Root);
    TreeDirty = true;
}

void Dispatcher::notifyWindowFocus(bool HasFocus)
{
    Focus.notifyWindowFocus(HasFocus);
    if (!HasFocus)
    {
        clearHover();   // 窗口失焦清悬停链(§5.4)
        clearPress();
    }
}

void Dispatcher::clearHover()
{
    UIPointerEvent E;
    E.Action = EPointerAction::Move;
    E.X = LastPointerPos.x();
    E.Y = LastPointerPos.y();
    E.Sequence = LastSequence;
    E.FrameId = LastFrameId;
    updateHover(nullptr, E);
}

// ---- 悬空防护(§5.2): 树结构变更后的事件入口惰性校验, 稳态零成本 ----
void Dispatcher::guardCachedPointers()
{
    if (!TreeDirty)
    {
        return;
    }
    auto validate_ = [this](Widget*& P) noexcept {
        if (P && !P->isAttachedTo(&Root))
        {
            P = nullptr;
        }
    };
    validate_(Hover);
    validate_(Primary.Capture);
    validate_(Primary.Source);
    Focus.validate(&Root);
    Modals.validate(&Root);
    if (HitCache && !HitCache->isAttachedTo(&Root))
    {
        HitCache = nullptr;
        HitCacheisValid = false;
    }
    TreeDirty = false;
}

Widget* Dispatcher::hitTest(Point P)
{
    // 命中缓存: 上次命中目标仍含点且仍挂树 → 复用; 否则全树遍历(§15.1).
    // 评审 P2-4 修复: 缓存判定用局部坐标(自身矩形 [0,W)x[0,H)), 与
    // localizePoint 的坐标空间一致 —— 原实现误用父空间 containsPoint,
    // 非零原点控件的缓存恒不命中.
    if (HitCacheisValid && HitCache && HitCache->isAttachedTo(&Root))
    {
        const Point Local = HitCache->localizePoint(P);
        if (HitCache->isVisible() && HitCache->isAcceptEvents() &&
            HitCache->containsLocalPoint(Local))
        {
            return HitCache;
        }
    }
    ++FullhitTestCount;
    Widget* Scope = Modals.top();
    Widget* Hit = (Scope ? Scope : &Root)->hitTest(P);
    HitCache = Hit;
    HitCacheisValid = true;
    return Hit;
}

// ---- 悬停链 diff(固定缓冲零分配; Enter 浅→深, Leave 深→浅, §5.2) ----
void Dispatcher::updateHover(Widget* NewTarget, UIPointerEvent const& SourceEvent)
{
    std::array<Widget*, MaxUIDepth> Old{};
    std::array<Widget*, MaxUIDepth> New{};
    size_t OldN = 0, NewN = 0;
    for (Widget* W = Hover; W && OldN < MaxUIDepth; W = W->parent())
    {
        Old[OldN++] = W;
    }
    CAELUM_ASSERT(Hover == nullptr || OldN < MaxUIDepth, "Hover chain exceeds MaxUIDepth");
    for (Widget* W = NewTarget; W && NewN < MaxUIDepth; W = W->parent())
    {
        New[NewN++] = W;
    }
    CAELUM_ASSERT(NewTarget == nullptr || NewN < MaxUIDepth, "Hover chain exceeds MaxUIDepth");
    std::reverse(Old.begin(), Old.begin() + static_cast<std::ptrdiff_t>(OldN));
    std::reverse(New.begin(), New.begin() + static_cast<std::ptrdiff_t>(NewN));

    size_t Common = 0;
    while (Common < OldN && Common < NewN && Old[Common] == New[Common])
    {
        ++Common;
    }

    UIPointerEvent E;
    E.Action = EPointerAction::Move;
    E.X = SourceEvent.X;
    E.Y = SourceEvent.Y;
    E.Sequence = SourceEvent.Sequence;
    E.FrameId = SourceEvent.FrameId;

    for (size_t I = OldN; I > Common; --I)   // Leave 深→浅
    {
        Widget* W = Old[I - 1];
        W->setStateBits(EWidgetState::Hovered, false);
        W->onPointerLeave(E, W->localizePoint({E.X, E.Y}));
        invokeWidgetHandler(*W, EWidgetEvent::HoverLeave, W->localizePoint({E.X, E.Y}));
    }
    for (size_t I = Common; I < NewN; ++I)   // Enter 浅→深
    {
        Widget* W = New[I];
        W->setStateBits(EWidgetState::Hovered, true);
        W->onPointerEnter(E, W->localizePoint({E.X, E.Y}));
        invokeWidgetHandler(*W, EWidgetEvent::HoverEnter, W->localizePoint({E.X, E.Y}));
    }
    Hover = NewTarget;
}

void Dispatcher::updateCursor(Widget* HoverTarget)
{
    const ECursorShape Shape =
        HoverTarget ? HoverTarget->cursorShape() : ECursorShape::Arrow;
    if (Shape == LastCursor)
    {
        return;
    }
    LastCursor = Shape;
    if (!OnCursorChanged.isEmpty())
    {
        OnCursorChanged(Shape);   // 仅变化时通知平台(§6.3)
    }
}

EventReply Dispatcher::dispatchPointer(Widget* Target, bool Bubble, UIPointerEvent& Event,
                                       EventReply (Widget::*Fn)(UIPointerEvent const&, Point))
{
    if (!Target)
    {
        return EventReplyUnhandled;
    }
    Event.Phase = ERoutePhase::Target;
    EventReply Reply = (Target->*Fn)(Event, Target->localizePoint({Event.X, Event.Y}));
    if (Reply.Handled || !Bubble)
    {
        return Reply;
    }
    Event.Phase = ERoutePhase::Bubble;
    for (Widget* P = Target->parent(); P; P = P->parent())
    {
        if ((P->*Fn)(Event, P->localizePoint({Event.X, Event.Y})).Handled)
        {
            return EventReplyHandled;
        }
    }
    return EventReplyUnhandled;
}

EventReply Dispatcher::dispatchKey(Widget* Target, UIKeyEvent const& Event)
{
    if (!Target)
    {
        return EventReplyUnhandled;
    }
    EventReply Reply = Event.Down ? Target->onkeydown(Event) : Target->onkeyup(Event);
    if (Reply.Handled)
    {
        return Reply;
    }
    for (Widget* P = Target->parent(); P; P = P->parent())
    {
        EventReply ParentReply = Event.Down ? P->onkeydown(Event) : P->onkeyup(Event);
        if (ParentReply.Handled)
        {
            return EventReplyHandled;
        }
    }
    return EventReplyUnhandled;
}

void Dispatcher::processPointerEvent(UIPointerEvent Event)
{
    assertOwnerThread();
    guardCachedPointers();
    // 派发深度守卫(评审 P0-1): 期间脱离的控件转入根延迟销毁队列.
    WidgetDestroyQueue* Queue = Root.destroyQueue().get();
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

    LastPointerPos = {Event.X, Event.Y};
    LastSequence = Event.Sequence;
    LastFrameId = Event.FrameId;

    switch (Event.Action)
    {
    case EPointerAction::Down:
        {
            Widget* Target = hitTest({Event.X, Event.Y});
            if (!Target)
            {
                // 点背景: 清焦点(桌面惯例); 模态期间背景点击被屏障吞掉(§5.5).
                Focus.clear();
                updateHover(nullptr, Event);
                Modals.notifyBarrierClick();
                return;
            }
            if (Target->isFocusable() && Target->isEffectivelyEnabled())
            {
                Focus.requestFocus(Target);   // 按下即聚焦(桌面惯例)
            }
            Primary = {Target, Target, {Event.X, Event.Y}, false, Event.Button, Event.Sequence};
            updateHover(Target, Event);   // 悬停钉在 Target
            dispatchPointer(Target, /*Bubble*/ true, Event, &Widget::onPointerDown);
            // JSON 处理器(补充方案 §2.3): 与虚拟钩子正交 —— 即使控件消费事件
            // (如 Button), 已绑定的处理器仍触发; 未绑定则零副作用.
            invokeWidgetHandler(*Target, EWidgetEvent::Pressed,
                                Target->localizePoint({Event.X, Event.Y}));
            break;
        }
    case EPointerAction::Up:
        {
            if (!Primary.Capture)
            {
                return;   // 无按下状态则忽略
            }
            Widget* Current = hitTest({Event.X, Event.Y});
            // 捕获者优先: 拖出控件也能复位按压态(§5.3).
            dispatchPointer(Primary.Capture, /*Bubble*/ false, Event, &Widget::onPointerUp);
            invokeWidgetHandler(*Primary.Capture, EWidgetEvent::Up,
                                Primary.Capture->localizePoint({Event.X, Event.Y}));
            if (Current && Current == Primary.Source)
            {
                // 按下释放同目标 → Clicked(参考语义).
                dispatchPointer(Current, /*Bubble*/ true, Event, &Widget::onPointerClicked);
                EWidgetEvent const ClickEvent =
                    Event.Clicks >= 2 ? EWidgetEvent::DoubleClick : EWidgetEvent::Click;
                invokeWidgetHandler(*Current, ClickEvent,
                                    Current->localizePoint({Event.X, Event.Y}));
            }
            clearPress();
            // 回调可能重建/移除控件(点击关闭对话框): 重新命中后再重建悬停,
            // 避免悬停指针指向已入延迟销毁队列的控件(评审 P0-1).
            Current = hitTest({Event.X, Event.Y});
            updateHover(Current, Event);
            break;
        }
    case EPointerAction::Move:
        {
            if (Primary.Capture)
            {
                // 捕获期间: Move 只给捕获者(悬停钉住, 无 Enter/Leave 风暴).
                if (!Primary.DragStarted &&
                    distanceSquared({Event.X, Event.Y}, Primary.DownPos) > DragThresholdSq)
                {
                    Primary.DragStarted = true;
                    Primary.Capture->onDragStarted(
                        {Primary.DownPos, {Event.X, Event.Y}, Event.Sequence});
                }
                dispatchPointer(Primary.Capture, /*Bubble*/ false, Event, &Widget::onPointerMoved);
                return;
            }
            Widget* Target = hitTest({Event.X, Event.Y});
            updateHover(Target, Event);
            if (Target)
            {
                // Move 只派发目标, 不冒泡(每帧上千次, §5.3).
                dispatchPointer(Target, /*Bubble*/ false, Event, &Widget::onPointerMoved);
            }
            updateCursor(Target);
            break;
        }
    case EPointerAction::Scroll:
        {
            Widget* Target = hitTest({Event.X, Event.Y});
            if (Target)
            {
                // 悬停目标 + 冒泡(滚轮链式落点: 内层滚到底, 外层继续).
                dispatchPointer(Target, /*Bubble*/ true, Event, &Widget::onPointerWheel);
            }
            break;
        }
    }
}

void Dispatcher::ProcessKeyEvent(UIKeyEvent Event)
{
    assertOwnerThread();
    guardCachedPointers();
    WidgetDestroyQueue* Queue = Root.destroyQueue().get();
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
    if (!Focus.isWindowFocused())
    {
        return;
    }

    // Tab: 焦点链上最近的文本处理器先声明(评审 P1-3 修复, §5.4 规格);
    // 否则才走焦点导航(模态陷阱在栈顶).
    if (Event.Down && Event.Key == EKey::Tab)
    {
        for (Widget* W = Focus.focused(); W; W = W->parent())
        {
            if (auto* Text = W->asTextInputHandler())
            {
                if (Text->wantsKeyForText(Event))
                {
                    dispatchKey(Focus.focused(), Event);   // 编辑器吃掉 Tab
                    return;
                }
                break;   // 最近的处理器不让路 → 焦点导航(§5.4)
            }
        }
        Widget* Scope = Modals.top();
        if (!Scope)
        {
            Scope = &Root;
        }
        Focus.advance(Scope, hasModifier(Event.Modifiers, EKeyModifier::Shift));
        return;
    }

    Widget* F = Focus.focused();
    if (F)
    {
        if (auto* Text = F->asTextInputHandler(); Text && Text->wantsKeyForText(Event))
        {
            // 编辑器声明吃掉其它按键(§5.4/§5.7).
            dispatchKey(F, Event);
            return;
        }
        if (dispatchKey(F, Event).Handled)
        {
            return;
        }
    }
    if (Event.Down && !OnUnhandledKey.isEmpty())
    {
        OnUnhandledKey(Event);   // 未消费按键 → 动作表(§5.6)
    }
}

void Dispatcher::ProcessTextEvent(UITextEvent Event)
{
    assertOwnerThread();
    guardCachedPointers();
    WidgetDestroyQueue* Queue = Root.destroyQueue().get();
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

    if (!Focus.isWindowFocused())
    {
        return;
    }
    // 冒泡找第一个 ITextInputHandler(§5.7).
    for (Widget* W = Focus.focused(); W; W = W->parent())
    {
        if (auto* Handler = W->asTextInputHandler())
        {
            Handler->handleTextEvent(Event);
            return;
        }
    }
}

} // namespace caelum::ui
