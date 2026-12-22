// UiApplication.cpp — UI 应用门面实现(补充方案 §0/§2/§3).
//
// 跨窗口职责:
//   * 指针: 按 (Layer, ZOrder, CreateSeq) 窗口级命中 → 激活仲裁 →
//     局部坐标派发; schema.moveable 窗口空区按下即拖动;
//   * 激活: activation_policy(Always/Auto/Never)约束 + 同帧冲突顺序
//     (模态 > 弹层 > Layer > zorder > 后请求), 帧末生效;
//   * 键盘: 活跃窗口派发 → 未消费进快捷键表 → Esc/关闭语义;
//   * 窗口事件 → 总线内置 topic; 内置命令执行。

#include <caelum/UiApplication.hpp>

#include <caelum/Root.hpp>
#include <caelum/UiManifest.hpp>

namespace caelum::ui {

namespace {

int32_t activationRank(UiWindow const& Window)
{
    // 仲裁顺序(§2.2): 模态 > 焦点栈顶弹层(Overlay) > Layer > zorder.
    int32_t const LayerScore = static_cast<int32_t>(Window.layer()) * 10000;
    return LayerScore + Window.zorder();
}

bool windowMatchesTarget(UiWindow const& Window, UiBusTarget const& Target)
{
    switch (Target.Kind)
    {
    case UiBusTarget::EKind::Key:
        return Window.key() == Target.Value;
    case UiBusTarget::EKind::Group:
        return Window.schema().Group == Target.Value;
    case UiBusTarget::EKind::Tag:
        for (std::string const& Tag : Window.schema().Tags)
        {
            if (Tag == Target.Value)
            {
                return true;
            }
        }
        return false;
    case UiBusTarget::EKind::Broadcast:
        return true;
    }
    return false;
}

} // namespace

UiApplication::UiApplication()
{
    Windows.OnWindowEvent.subscribe<UiApplication, &UiApplication::onWindowEvent>(this);
    Windows.OnWindowCreated.subscribe<UiApplication, &UiApplication::onWindowCreated>(this);
    Router.OnOpenRoute = [this](UiRouteDesc const& Desc, UiParamMap const& Params) {
        return onOpenRoute(Desc, Params);
    };
    Shortcuts.OnInvoke = [this](UiShortcutDesc const& Desc) {
        return onShortcutInvoke(Desc);
    };
}

UiApplication::~UiApplication() = default;

std::expected<void, std::string> UiApplication::loadManifest(std::string_view Path)
{
    auto Parsed = parseManifestFile(Path);
    if (!Parsed)
    {
        return std::unexpected(Parsed.error());
    }
    UiManifest const& Manifest = *Parsed;

    // 窗口声明(key → 文件, §4).
    for (UiWindowDecl const& Decl : Manifest.Windows)
    {
        Windows.declareWindow(Decl.Key, Decl.File);
    }
    // 启动窗口(§4): startup() 时按序打开.
    StartupWindows = Manifest.StartupWindows;
    // 路由表(§3.1).
    for (UiRouteDesc const& Desc : Manifest.Routes)
    {
        std::string Error;
        if (!Router.registerRoute(Desc, &Error))
        {
            return std::unexpected("routes: " + Error);
        }
    }
    // 快捷键表(§3.2).
    for (UiShortcutDesc const& Desc : Manifest.Shortcuts)
    {
        std::string Error;
        if (!Shortcuts.addShortcut(Desc, &Error))
        {
            return std::unexpected("shortcuts: " + Error);
        }
    }
    // 音频总线树(§3.4).
    for (UiAudioBusDesc const& Desc : Manifest.Buses)
    {
        std::string Error;
        if (!Media.addBus(Desc, &Error))
        {
            return std::unexpected("buses: " + Error);
        }
    }
    return {};
}

void UiApplication::startup()
{
    // 引擎启动时按序打开清单声明的启动窗口(§4).
    for (UiStartupWindowDesc const& Desc : StartupWindows)
    {
        UiOpenOptions Options;
        Options.Params = Desc.Params;
        Options.Activate = Desc.Activate;
        std::expected<UiWindow*, std::string> Opened = Windows.open(Desc.Window, Options);
        if (Opened && Desc.Activate)
        {
            requestActivation(**Opened, /*UserGesture*/ false);
        }
    }
}

void UiApplication::processPointerEvent(UiPointerEvent Event)
{
    // 窗口拖动(§3.2): 空区按下 + schema.moveable → 拖动窗口.
    if (Event.Action == EPointerAction::Move && DraggingWindow)
    {
        Point const NewPosition{Event.X - DragOffset.x(), Event.Y - DragOffset.y()};
        Windows.moveWindow(*DraggingWindow, NewPosition);
        DragMoved = true;
        return;
    }
    if (Event.Action == EPointerAction::Up && DraggingWindow)
    {
        UiWindow* const Dragged = DraggingWindow;
        endWindowDrag();
        if (!DragMoved)
        {
            // 无位移的按下-释放: 透传给窗口内派发(点击语义).
            UiPointerEvent Local = Event;
            Local.X -= Dragged->position().x();
            Local.Y -= Dragged->position().y();
            if (Dragged->root())
            {
                Dragged->root()->processPointerEvent(Local);
            }
        }
        return;
    }

    UiWindow* const Target = hitTestWindow({Event.X, Event.Y});
    if (!Target)
    {
        return;   // 背景: 无窗口命中
    }

    // 激活仲裁(§2.2).
    if (Target != ActiveWindow)
    {
        requestActivation(*Target, /*UserGesture*/ true);
    }

    // 局部坐标派发; 空区按下且可拖动 → 开始窗口拖动.
    UiPointerEvent Local = Event;
    Local.X -= Target->position().x();
    Local.Y -= Target->position().y();
    if (Event.Action == EPointerAction::Down && Target->schema().Moveable &&
        Target->root() && !Target->root()->hitTest({Local.X, Local.Y}))
    {
        beginWindowDrag(*Target, {Local.X, Local.Y});
        return;
    }
    if (Target->root())
    {
        Target->root()->processPointerEvent(Local);
    }
}

void UiApplication::processKeyEvent(UiKeyEvent Event)
{
    // 无活跃窗口 → 激活 Z 序最前的可聚焦窗口(Auto 策略兜底).
    if (!ActiveWindow)
    {
        for (UiWindow* Window : Windows.orderedWindows())
        {
            if (Window->isShown() && Window->schema().Active && Window->schema().Focusable)
            {
                requestActivation(*Window, /*UserGesture*/ false);
                break;
            }
        }
    }
    if (!ActiveWindow || !ActiveWindow->root())
    {
        return;
    }
    // Esc 语义(§2.5): close_on_escape / transient 窗口自动关闭.
    if (Event.Down && Event.Key == EKey::Escape)
    {
        if (ActiveWindow->schema().CloseOnEscape ||
            ActiveWindow->schema().Lifetime == EWindowLifetime::Transient)
        {
            Windows.close(*ActiveWindow);
            return;
        }
    }
    ActiveWindow->root()->ProcessKeyEvent(Event);   // 未消费经 OnUnhandledKey 回这里
}

void UiApplication::processTextEvent(UiTextEvent Event)
{
    if (ActiveWindow && ActiveWindow->root())
    {
        ActiveWindow->root()->ProcessTextEvent(Event);
    }
}

void UiApplication::frame()
{
    ++FrameCounter;
    activatePending();
    Windows.flushDestroyed();
}

bool UiApplication::requestActivation(UiWindow& Window, bool UserGesture)
{
    UiWindowSchema const& Schema = Window.schema();
    if (!Schema.Active || !Schema.Focusable)
    {
        return false;
    }
    if (!Window.isShown())
    {
        return false;
    }
    // 策略约束(§2.2): Never 仅用户手势; Auto 用户手势或无活跃窗口; Always 总是.
    switch (Schema.ActivationPolicy)
    {
    case EActivationPolicy::Never:
        if (!UserGesture)
        {
            return false;
        }
        break;
    case EActivationPolicy::Auto:
        if (!UserGesture && ActiveWindow)
        {
            return false;
        }
        break;
    case EActivationPolicy::Always:
        break;
    }
    // 同帧多请求: 记录候选, 帧末按 (Rank, Sequence) 生效(§2.2).
    PendingActivations.push_back({&Window, UserGesture, activationRank(Window),
                                  ActivationSequence++});
    return true;
}

void UiApplication::setActiveWindow(UiWindow* Window)
{
    if (Window == ActiveWindow)
    {
        return;
    }
    UiWindow* const Old = ActiveWindow;
    if (Old)
    {
        if (Old->root())
        {
            Old->root()->notifyWindowFocus(false);
        }
        Old->ActiveFlag = false;
        Old->fireEvent(EWindowEvent::Blur);
        closeTransientIfNeeded(Old);
    }
    ActiveWindow = Window;
    Windows.setActive(Window);
    Media.setActiveWindow(Window);
    if (Window)
    {
        Window->ActiveFlag = true;
        Window->fireEvent(EWindowEvent::Focus);
        Bus.publish("window.focused", std::string(Window->key()), Window);
        if (Window->root())
        {
            Window->root()->notifyWindowFocus(true);
            // restore_focus=false → 聚焦焦点链首(§2.6).
            if (!Window->schema().RestoreFocus)
            {
                FocusManager& Focus = Window->root()->focus();
                Focus.clear();
                Widget* const Scope = Window->root()->modals().top();
                Focus.advance(Scope ? Scope : Window->root(), /*Backward*/ false);
            }
        }
    }
}

UiWindow* UiApplication::hitTestWindow(Point Position) const
{
    for (UiWindow* Window : Windows.orderedWindows())
    {
        if (!Window->isShown() || !Window->schema().Active || !Window->schema().HitTestable)
        {
            continue;
        }
        Point const P = Window->position();
        Size const S = Window->size();
        if (Position.x() >= P.x() && Position.y() >= P.y() &&
            Position.x() < P.x() + S.x() && Position.y() < P.y() + S.y())
        {
            return Window;
        }
    }
    return nullptr;
}

void UiApplication::sendBusTarget(UiBusTarget const& Target, UiBusMessage Message)
{
    std::vector<UiWindow*> Recipients;
    for (UiWindow* Window : Windows.orderedWindows())
    {
        if (windowMatchesTarget(*Window, Target))
        {
            Recipients.push_back(Window);
        }
    }
    UiWindowBus::deliverTo(Recipients, Message);
}

void UiApplication::quit()
{
    OnQuit();
}

bool UiApplication::runCommand(std::string_view Command, UiWindow* Target)
{
    if (Command == "window.close")
    {
        if (Target)
        {
            Windows.close(*Target);
        }
        return Target != nullptr;
    }
    if (Command == "window.minimize")
    {
        if (Target)
        {
            Windows.minimize(*Target);
        }
        return Target != nullptr;
    }
    if (Command == "window.maximize")
    {
        if (Target)
        {
            Windows.maximize(*Target);
        }
        return Target != nullptr;
    }
    if (Command == "window.restore")
    {
        if (Target)
        {
            Windows.restore(*Target);
        }
        return Target != nullptr;
    }
    if (Command == "window.cycle")
    {
        std::vector<UiWindow*> const Ordered = Windows.orderedWindows();
        for (size_t Index = 0; Index < Ordered.size(); ++Index)
        {
            if (Ordered[Index] == ActiveWindow)
            {
                UiWindow* const Next =
                    Ordered[(Index + 1) % Ordered.size()];
                requestActivation(*Next, /*UserGesture*/ true);
                return true;
            }
        }
        return false;
    }
    if (Command == "window.toggle_fullscreen")
    {
        if (!Target)
        {
            return false;
        }
        UiWindow* const Current = Media.fullscreenOf(Target->schema().FullscreenGroup);
        if (Current == Target)
        {
            Media.exitFullscreen(*Target);
        }
        else
        {
            Media.requestFullscreen(*Target);
        }
        return true;
    }
    if (Command == "route.back")
    {
        return Router.back();
    }
    if (Command == "route.forward")
    {
        return Router.forward();
    }
    if (Command == "media.play_pause")
    {
        if (UiWindow* const MediaWindow = Media.mediaTarget())
        {
            Media.togglePaused(*MediaWindow);
            return true;
        }
        return false;
    }
    if (Command == "media.mute")
    {
        if (UiWindow* const MediaWindow = Media.mediaTarget())
        {
            MediaWindow->setMuted(!MediaWindow->isMuted());
            return true;
        }
        return false;
    }
    if (Command == "media.stop")
    {
        if (UiWindow* const MediaWindow = Media.mediaTarget())
        {
            Media.endAudio(*MediaWindow);
            return true;
        }
        return false;
    }
    if (Command == "focus.next" || Command == "focus.prev")
    {
        if (!ActiveWindow || !ActiveWindow->root())
        {
            return false;
        }
        Widget* const Scope = ActiveWindow->root()->modals().top();
        return ActiveWindow->root()->focus().advance(
            Scope ? Scope : ActiveWindow->root(), Command == "focus.prev");
    }
    if (Command == "app.quit")
    {
        quit();
        return true;
    }
    return false;
}

bool UiApplication::onShortcutInvoke(UiShortcutDesc const& Desc)
{
    if (!Desc.Command.empty())
    {
        return runCommand(Desc.Command, ActiveWindow);
    }
    if (!Desc.Handler.empty())
    {
        // 处理器 id: 命令处理器注册表(§3.2).
        if (ActiveWindow)
        {
            return handlers().invokeCommand(Desc.Handler, *ActiveWindow);
        }
        return false;
    }
    return false;
}

void UiApplication::onWindowEvent(UiWindow& Window, EWindowEvent Event)
{
    // 窗口事件 → 总线内置 topic(§3.3).
    std::string_view Topic;
    switch (Event)
    {
    case EWindowEvent::Open:
        Topic = "window.opened";
        break;
    case EWindowEvent::Destroy:
        Topic = "window.closed";
        break;
    case EWindowEvent::Focus:
        Topic = "window.focused";
        break;
    default:
        return;
    }
    Bus.publish(Topic, std::string(Window.key()), &Window);
}

void UiApplication::onWindowCreated(UiWindow& Window)
{
    if (Window.root())
    {
        // 未消费按键 → 快捷键表(§3.2 键盘路由第 4 步).
        Window.root()->dispatcher().OnUnhandledKey.subscribe<UiApplication,
            &UiApplication::onUnhandledKey>(this);
    }
}

void UiApplication::onUnhandledKey(UiKeyEvent const& Event)
{
    if (!Shortcuts.dispatch(Event, ActiveWindow))
    {
        return;
    }
}

UiWindow* UiApplication::onOpenRoute(UiRouteDesc const& Desc, UiParamMap const& Params)
{
    UiOpenOptions Options;
    Options.Mode = Desc.Mode;
    Options.Params = Params;
    Options.Relationship = Desc.Relationship;
    Options.ParentKey = Desc.Parent;
    Options.Activate = Desc.Activate;
    Options.OpenerKey = ActiveWindow ? std::string(ActiveWindow->key()) : std::string();
    auto Opened = Windows.open(Desc.Window, Options);
    if (!Opened)
    {
        return nullptr;
    }
    UiWindow* const Window = *Opened;
    if (Desc.Activate && Window->schema().ActivateOnShow)
    {
        requestActivation(*Window, /*UserGesture*/ false);
    }
    Bus.publish("route.changed", Desc.Path, Window);
    return Window;
}

void UiApplication::beginWindowDrag(UiWindow& Window, Point LocalPoint)
{
    DraggingWindow = &Window;
    DragOffset = LocalPoint;
    DragMoved = false;
}

void UiApplication::endWindowDrag()
{
    DraggingWindow = nullptr;
    DragMoved = false;
}

void UiApplication::activatePending()
{
    if (PendingActivations.empty())
    {
        return;
    }
    PendingActivation Best = PendingActivations.front();
    for (PendingActivation const& Candidate : PendingActivations)
    {
        if (Candidate.Rank > Best.Rank ||
            (Candidate.Rank == Best.Rank && Candidate.Sequence > Best.Sequence))
        {
            Best = Candidate;
        }
    }
    PendingActivations.clear();
    if (Best.Window)
    {
        setActiveWindow(Best.Window);
    }
}

void UiApplication::closeTransientIfNeeded(UiWindow* LostWindow)
{
    if (LostWindow && LostWindow->schema().Lifetime == EWindowLifetime::Transient &&
        LostWindow->state() != EWindowState::Closed &&
        LostWindow->state() != EWindowState::Destroyed)
    {
        Windows.close(*LostWindow);
    }
}

} // namespace caelum::ui
