// WindowManagerImpl.cpp — 窗口管理器前端实现: 窗口对象注册表 + 后端转发 +
// 生命周期事件 + Z 序/焦点/激活/关系/命令队列(A 方案 §4).
//
// GenericWindowImpl: 每窗口一个对象(实现 IGenericWindow), 承载状态机、
// 层级/Z 序、关系、Surface 生命周期、窗口间消息与跨线程命令投递。

#include <infra/platform/impl/ApplicationImpl.hpp>

#include <algorithm>

namespace infra::platform {

// 窗口对象实现(注册表持有; 后端 token 经 Owner 解析).
class GenericWindowImpl final : public infra::IGenericWindow {
public:
    GenericWindowImpl(WindowManagerImpl& Manager, WindowRef Ref,
                      EWindowRelationship Relationship, WindowRef Parent,
                      EWindowLayer Layer, int32_t ZOrder,
                      EActivationPolicy ActivationPolicy, bool HitTestable)
        : Manager(Manager), Ref(Ref), Relationship(Relationship), ParentRef(Parent),
          LayerValue(Layer), ZOrderValue(ZOrder), Activation(ActivationPolicy),
          HitTestable(HitTestable)
    {
    }

    [[nodiscard]] WindowRef ref() const noexcept override { return Ref; }
    [[nodiscard]] EWindowRelationship relationship() const noexcept override { return Relationship; }
    [[nodiscard]] WindowRef parentRef() const noexcept override { return ParentRef; }
    [[nodiscard]] EGenericWindowState state() const noexcept override { return State; }
    [[nodiscard]] bool requestClose() noexcept override {
        if (!Manager.isWindowValid(Ref)) return false;
        // 关闭否决: 处理器返回 false 阻止关闭(状态回到 Shown).
        if (CloseHandler && !CloseHandler()) {
            return false;
        }
        State = EGenericWindowState::Closing;
        PlatformEvent Event;
        Event.Type = EEventType::WindowCloseRequested;
        Event.Window = Ref;
        (void)Manager.Owner.post(std::move(Event));
        return true;
    }
    void destroy() noexcept override { (void)Manager.destroyWindow(Ref); }
    void setLayer(EWindowLayer Layer) noexcept override {
        LayerValue = Layer;
        Manager.rebuildOrder();
    }
    [[nodiscard]] EWindowLayer layer() const noexcept override { return LayerValue; }
    void setZOrder(int32_t ZOrder) noexcept override {
        if (Relationship == EWindowRelationship::Owned) return;   // 强制宿主 + 1
        ZOrderValue = ZOrder;
        Manager.enforceOwnedZOrder(Ref);
        Manager.rebuildOrder();
    }
    [[nodiscard]] int32_t zOrder() const noexcept override { return ZOrderValue; }
    void setAlwaysOnTop(bool Value) noexcept override {
        LayerValue = Value ? EWindowLayer::Top : EWindowLayer::Normal;
        (void)Manager.setAlwaysOnTop(Ref, Value);
        Manager.rebuildOrder();
    }
    [[nodiscard]] bool raise() noexcept override { return Manager.raiseWindow(Ref); }
    [[nodiscard]] bool isFocused() const noexcept override { return Manager.FocusedWindow == Ref; }
    void requestActivation(bool UserGesture) noexcept override {
        (void)Manager.requestActivation(Ref, UserGesture);
    }
    void setFocusPolicy(EFocusPolicy) noexcept override {
        // 策略暂存: 输入路由消费(UI 层经窗口对象查询).
    }
    [[nodiscard]] SurfaceRef createSurface(SurfaceDescriptor const& Desc) noexcept override {
        SurfaceDescriptor WithWindow = Desc;
        WithWindow.Window = Ref;
        SurfaceRef Surface = Manager.Owner.surfaceManager().createSurface(WithWindow);
        if (Surface != InvalidSurface) SurfaceValue = Surface;
        return Surface;
    }
    void destroySurface() noexcept override {
        if (SurfaceValue != InvalidSurface) {
            (void)Manager.Owner.surfaceManager().destroySurface(SurfaceValue);
            SurfaceValue = InvalidSurface;
        }
    }
    [[nodiscard]] bool presentSurface() noexcept override {
        return SurfaceValue != InvalidSurface && Manager.Owner.surfaceManager().presentSurface(SurfaceValue);
    }
    [[nodiscard]] SurfaceInfo surfaceInfo() const noexcept override {
        return SurfaceValue != InvalidSurface ? Manager.Owner.surfaceManager().getSurfaceInfo(SurfaceValue)
                                              : SurfaceInfo{};
    }
    void publish(std::string_view Topic, std::string Payload) noexcept override {
        // 窗口间广播: 管理器级订阅表(见 WindowManagerImpl::publishTopic).
        Manager.publishTopic(Topic, std::move(Payload), Ref);
    }
    void send(WindowRef Target, std::string Payload) noexcept override {
        Manager.deliverMessage(Target, {"", std::move(Payload), Ref});
    }
    void setMessageHandler(MessageHandler Handler) override { OnMessage = std::move(Handler); }
    void setCloseHandler(CloseHandler Handler) override { CloseHandler = std::move(Handler); }
    [[nodiscard]] bool postCommand(WindowCommand Command) noexcept override {
        Command.Target = Ref;
        return Manager.enqueueCommand(std::move(Command));
    }
    [[nodiscard]] WindowState stateSnapshot() const noexcept override {
        return Manager.getState(Ref);
    }
    [[nodiscard]] NativeWindowHandle nativeHandle() const noexcept override {
        return Manager.getNativeHandle(Ref);
    }

    // ---- 管理器内部访问 ----
    WindowManagerImpl& Manager;
    WindowRef Ref;
    EWindowRelationship Relationship;
    WindowRef ParentRef;
    EWindowLayer LayerValue;
    int32_t ZOrderValue;
    EActivationPolicy Activation;
    bool HitTestable{true};
    EGenericWindowState State{EGenericWindowState::Created};
    SurfaceRef SurfaceValue{InvalidSurface};
    IGenericWindow::MessageHandler OnMessage;
    IGenericWindow::CloseHandler CloseHandler;
};

// 校验创建参数(匿名命名空间; 与 infra::platform 无冲突).
namespace {
[[nodiscard]] bool validateDescriptor(WindowDescriptor const& Desc) noexcept {
    if (Desc.Bounds.Width <= 0 || Desc.Bounds.Height <= 0) {
        return false;
    }
    if (Desc.MinWidth != 0 && Desc.MaxWidth != 0 && Desc.MinWidth > Desc.MaxWidth) {
        return false;
    }
    if (Desc.MinHeight != 0 && Desc.MaxHeight != 0 && Desc.MinHeight > Desc.MaxHeight) {
        return false;
    }
    return true;
}
} // namespace

WindowManagerImpl::WindowManagerImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

WindowManagerImpl::~WindowManagerImpl() = default;

WindowRef WindowManagerImpl::createWindow(WindowDescriptor const& Desc) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "createWindow: 平台未初始化");
        return InvalidWindow;
    }
    if (!validateDescriptor(Desc)) {
        setError(EStatus::InvalidArgument, "createWindow: 尺寸须为正, 且 Min <= Max");
        return InvalidWindow;
    }
    if (Desc.Parent != InvalidWindow && !isWindowValid(Desc.Parent)) {
        setError(EStatus::InvalidHandle, "createWindow: 父窗口句柄无效");
        return InvalidWindow;
    }

    IApplicationBackend *Backend = Owner.backend();
    uint64_t const Token = Owner.allocateWindowToken();
    if (!Backend->createNativeWindow(Token, Desc)) {
        PlatformError Error;
        Error.Code    = EStatus::Error;
        Error.Message = "createWindow: 后端创建窗口失败: ";
        Error.Message += Backend->getBackendError();
        LastError = Error;
        return InvalidWindow;
    }

    WindowRef const Ref = Windows.insert(Token);
    if (Ref == InvalidWindow) {
        Backend->destroyNativeWindow(Token);
        setError(EStatus::Error, "createWindow: 窗口句柄表容量耗尽");
        return InvalidWindow;
    }
    TokenToRef.emplace(Token, Ref);

    // 窗口对象注册(A 方案: 状态机/层级/关系承载).
    auto Object = std::make_unique<GenericWindowImpl>(
        *this, Ref, Desc.Relationship, Desc.Parent, Desc.Layer, Desc.ZOrder,
        Desc.ActivationPolicy, Desc.HitTestable);
    WindowObjects.emplace(Ref, std::move(Object));
    if (Desc.Relationship == EWindowRelationship::Owned && Desc.Parent != InvalidWindow) {
        enforceOwnedZOrder(Desc.Parent);   // 入表后强制(此前为创建前调用, 首次不生效)
    }
    rebuildOrder();

    PlatformEvent Event;
    Event.Type   = EEventType::WindowCreated;
    Event.Window = Ref;
    (void)Owner.post(std::move(Event));
    return Ref;
}

bool WindowManagerImpl::destroyWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    // 级联: owned 与 child 先销毁.
    destroyCascade(Window);
    if (!Windows.isValid(Window)) {
        return true;   // 已被级联销毁
    }
    WindowObjects.erase(Window);
    Owner.backend()->destroyNativeWindow(Token);
    Windows.erase(Window);
    TokenToRef.erase(Token);
    if (FocusedWindow == Window) FocusedWindow = InvalidWindow;
    if (ActiveWindow == Window) ActiveWindow = InvalidWindow;
    rebuildOrder();

    PlatformEvent Event;
    Event.Type   = EEventType::WindowDestroyed;
    Event.Window = Window;
    (void)Owner.post(std::move(Event));
    return true;
}

void WindowManagerImpl::destroyCascade(WindowRef Window) noexcept {
    std::vector<WindowRef> Dependents;
    for (auto const& [Ref, Object] : WindowObjects) {
        (void)Object;
        if (Ref == Window) continue;
        if (auto* Obj = static_cast<GenericWindowImpl*>(WindowObjects[Ref].get())) {
            if (Obj->ParentRef == Window &&
                (Obj->Relationship == EWindowRelationship::Owned ||
                 Obj->Relationship == EWindowRelationship::Child)) {
                Dependents.push_back(Ref);
            }
        }
    }
    for (WindowRef Dependent : Dependents) {
        (void)destroyWindow(Dependent);
    }
}

void WindowManagerImpl::enforceOwnedZOrder(WindowRef Owner) noexcept {
    auto OwnerIt = WindowObjects.find(Owner);
    if (OwnerIt == WindowObjects.end()) return;
    auto* OwnerObj = static_cast<GenericWindowImpl*>(OwnerIt->second.get());
    int32_t const OwnerZ = OwnerObj->ZOrderValue;
    for (auto const& [Ref, Object] : WindowObjects) {
        (void)Ref;
        auto* Obj = static_cast<GenericWindowImpl*>(Object.get());
        if (Obj->Relationship == EWindowRelationship::Owned && Obj->ParentRef == Owner) {
            Obj->ZOrderValue = OwnerZ + 1;   // 强制持有者 + 1(不接受配置)
        }
    }
}

bool WindowManagerImpl::isWindowValid(WindowRef Window) const noexcept {
    return Windows.isValid(Window);
}

bool WindowManagerImpl::setTitle(WindowRef Window, std::string_view Title) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowTitle(Token, Title);
}

bool WindowManagerImpl::setBounds(WindowRef Window, Rectangle Bounds) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowBounds(Token, Bounds);
}

bool WindowManagerImpl::setMinimumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowMinimumSize(Token, Width, Height);
}

bool WindowManagerImpl::setMaximumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowMaximumSize(Token, Width, Height);
}

bool WindowManagerImpl::setResizable(WindowRef Window, bool Resizable) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowResizable(Token, Resizable);
}

bool WindowManagerImpl::setAlwaysOnTop(WindowRef Window, bool AlwaysOnTop) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->setNativeWindowAlwaysOnTop(Token, AlwaysOnTop);
    if (Ok) {
        if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
            Obj->LayerValue = AlwaysOnTop ? EWindowLayer::Top : EWindowLayer::Normal;
        }
        rebuildOrder();
    }
    return Ok;
}

bool WindowManagerImpl::setFullscreen(WindowRef Window, EFullscreenMode Mode, MonitorRef Target) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    uint64_t MonitorToken = 0;
    if (Target != InvalidMonitor) {
        MonitorToken = Owner.monitorManager().resolveToken(Target);
        if (MonitorToken == 0) {
            setError(EStatus::InvalidHandle, "setFullscreen: 目标显示器句柄无效");
            return false;
        }
    }
    return Owner.backend()->setNativeWindowFullscreen(Token, Mode, MonitorToken);
}

bool WindowManagerImpl::showWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->showNativeWindow(Token);
    if (Ok) updateWindowState(Window, EGenericWindowState::Shown);
    return Ok;
}

bool WindowManagerImpl::hideWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->hideNativeWindow(Token);
    if (Ok) updateWindowState(Window, EGenericWindowState::Hidden);
    return Ok;
}

bool WindowManagerImpl::minimizeWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->minimizeNativeWindow(Token);
    if (Ok) updateWindowState(Window, EGenericWindowState::Minimized);
    return Ok;
}

bool WindowManagerImpl::maximizeWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->maximizeNativeWindow(Token);
    if (Ok) updateWindowState(Window, EGenericWindowState::Maximized);
    return Ok;
}

bool WindowManagerImpl::restoreWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    bool const Ok = Owner.backend()->restoreNativeWindow(Token);
    if (Ok) updateWindowState(Window, EGenericWindowState::Shown);
    return Ok;
}

bool WindowManagerImpl::raiseWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->raiseNativeWindow(Token);
}

WindowState WindowManagerImpl::getState(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeWindowState(Token);
}

bool WindowManagerImpl::isFocused(WindowRef Window) const noexcept {
    return FocusedWindow == Window;
}

WindowRef WindowManagerImpl::getFocusedWindow() const noexcept {
    return FocusedWindow;   // 事件维护缓存(O(1); 替代原线性扫描)
}

SafeAreaInsets WindowManagerImpl::getSafeArea(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeSafeArea(Token);
}

KeyboardInsets WindowManagerImpl::getKeyboardInsets(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeKeyboardInsets(Token);
}

NativeWindowHandle WindowManagerImpl::getNativeHandle(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeWindowHandle(Token);
}

// ============================ 窗口对象与多窗口机制 ===========================

IGenericWindow* WindowManagerImpl::findWindow(WindowRef Window) noexcept {
    auto It = WindowObjects.find(Window);
    return It != WindowObjects.end() ? It->second.get() : nullptr;
}

void WindowManagerImpl::rebuildOrder() noexcept {
    OrderCache.clear();
    for (auto const& [Ref, Object] : WindowObjects) {
        (void)Ref;
        OrderCache.push_back(Object.get());
    }
    std::stable_sort(OrderCache.begin(), OrderCache.end(),
                     [](IGenericWindow const* L, IGenericWindow const* R) {
                         if (L->layer() != R->layer()) return L->layer() > R->layer();
                         if (L->zOrder() != R->zOrder()) return L->zOrder() > R->zOrder();
                         return L->ref() > R->ref();   // 创建序(句柄递增)作第三元
                     });
}

std::span<IGenericWindow* const> WindowManagerImpl::orderedWindows() const noexcept {
    return OrderCache;
}

bool WindowManagerImpl::setLayer(WindowRef Window, EWindowLayer Layer) noexcept {
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->setLayer(Layer);
        return true;
    }
    return false;
}

bool WindowManagerImpl::setZOrder(WindowRef Window, int32_t ZOrder) noexcept {
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->setZOrder(ZOrder);
        return true;
    }
    return false;
}

bool WindowManagerImpl::tryActivate(WindowRef Window, bool UserGesture) noexcept {
    auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window));
    if (!Obj) return false;
    switch (Obj->Activation) {
        case EActivationPolicy::Always:
            break;
        case EActivationPolicy::Auto:
            if (ActiveWindow != InvalidWindow && ActiveWindow != Window && !UserGesture) {
                return false;   // 已有活跃窗口且非用户手势 → 不抢占
            }
            break;
        case EActivationPolicy::Never:
            if (!UserGesture) return false;
            break;
    }
    // 排名仲裁: 活跃窗口为模态层时拒绝低层抢占.
    if (ActiveWindow != InvalidWindow && ActiveWindow != Window) {
        if (auto* Active = static_cast<GenericWindowImpl*>(findWindow(ActiveWindow))) {
            if (Active->LayerValue >= EWindowLayer::Modal && Obj->LayerValue < EWindowLayer::Modal) {
                return false;
            }
        }
    }
    ActiveWindow = Window;
    return true;
}

bool WindowManagerImpl::requestActivation(WindowRef Window, bool UserGesture) noexcept {
    bool const Activated = tryActivate(Window, UserGesture);
    if (Activated) {
        raiseWindow(Window);
    }
    return Activated;
}

WindowRef WindowManagerImpl::windowFromPoint(int32_t X, int32_t Y) const noexcept {
    for (IGenericWindow* Obj : OrderCache) {
        auto* Impl = static_cast<GenericWindowImpl const*>(Obj);
        if (!Impl->HitTestable || Impl->State == EGenericWindowState::Hidden ||
            Impl->State == EGenericWindowState::Closed) {
            continue;
        }
        WindowState const State = getState(Impl->Ref);
        if (!State.Visible || State.Minimized) continue;
        if (X >= State.Bounds.X && X < State.Bounds.X + static_cast<int32_t>(State.Bounds.Width) &&
            Y >= State.Bounds.Y && Y < State.Bounds.Y + static_cast<int32_t>(State.Bounds.Height)) {
            return Impl->Ref;
        }
        // 模态截断: 模态层窗口未命中时不再看其下的窗口.
        if (Impl->LayerValue >= EWindowLayer::Modal) {
            break;
        }
    }
    return InvalidWindow;
}

bool WindowManagerImpl::enqueueCommand(WindowCommand Command) noexcept {
    std::lock_guard Lock(CommandMutex);
    CommandBack.push_back(std::move(Command));
    return true;
}

void WindowManagerImpl::executeCommands() noexcept {
    {
        std::lock_guard Lock(CommandMutex);
        CommandFront.swap(CommandBack);
    }
    for (WindowCommand const& Command : CommandFront) {
        switch (Command.Kind) {
            case WindowCommand::EKind::SetTitle:
                (void)setTitle(Command.Target, Command.A);
                break;
            case WindowCommand::EKind::SetBounds:
                (void)setBounds(Command.Target, Command.Rect);
                break;
            case WindowCommand::EKind::Show:
                (void)showWindow(Command.Target);
                break;
            case WindowCommand::EKind::Hide:
                (void)hideWindow(Command.Target);
                break;
            case WindowCommand::EKind::Minimize:
                (void)minimizeWindow(Command.Target);
                break;
            case WindowCommand::EKind::Maximize:
                (void)maximizeWindow(Command.Target);
                break;
            case WindowCommand::EKind::Restore:
                (void)restoreWindow(Command.Target);
                break;
            case WindowCommand::EKind::Raise:
                (void)raiseWindow(Command.Target);
                break;
            case WindowCommand::EKind::SetLayer:
                (void)setLayer(Command.Target, Command.Layer);
                break;
            case WindowCommand::EKind::SetZOrder:
                (void)setZOrder(Command.Target, Command.I32);
                break;
            case WindowCommand::EKind::Destroy:
                (void)destroyWindow(Command.Target);
                break;
            case WindowCommand::EKind::Publish:
                publishTopic(Command.B, Command.A, Command.Target);
                break;
            case WindowCommand::EKind::Send: {
                // 按目标 key 解析(定向投递; 未知 key 退回发送者自身).
                WindowRef Target = Command.Target;
                auto const It = WindowKeys.find(Command.B);
                if (It != WindowKeys.end() && isWindowValid(It->second)) {
                    Target = It->second;
                }
                deliverMessage(Target, {"", Command.A, Command.Target});
                break;
            }
        }
    }
    CommandFront.clear();
}

void WindowManagerImpl::flushDestroyedWindows() noexcept {
    for (WindowRef Ref : PendingDestroy) {
        (void)destroyWindow(Ref);
    }
    PendingDestroy.clear();
}

void WindowManagerImpl::setWindowKey(WindowRef Window, std::string_view Key) noexcept {
    if (!isWindowValid(Window)) {
        return;
    }
    if (Key.empty()) {
        // 空 key = 注销(移除该窗口全部 key).
        for (auto It = WindowKeys.begin(); It != WindowKeys.end();) {
            if (It->second == Window) {
                It = WindowKeys.erase(It);
            } else {
                ++It;
            }
        }
        return;
    }
    WindowKeys.insert_or_assign(std::string(Key), Window);
}

void WindowManagerImpl::observeEvent(PlatformEvent const& Event) noexcept {
    switch (Event.Type) {
        case EEventType::WindowFocusGained:
            FocusedWindow = Event.Window;
            break;
        case EEventType::WindowFocusLost:
            if (FocusedWindow == Event.Window) FocusedWindow = InvalidWindow;
            break;
        case EEventType::WindowShown:
            updateWindowState(Event.Window, EGenericWindowState::Shown);
            break;
        case EEventType::WindowHidden:
            updateWindowState(Event.Window, EGenericWindowState::Hidden);
            break;
        case EEventType::WindowMinimized:
            updateWindowState(Event.Window, EGenericWindowState::Minimized);
            break;
        case EEventType::WindowMaximized:
            updateWindowState(Event.Window, EGenericWindowState::Maximized);
            break;
        case EEventType::WindowRestored:
            updateWindowState(Event.Window, EGenericWindowState::Shown);
            break;
        case EEventType::WindowDestroyed:
            if (FocusedWindow == Event.Window) FocusedWindow = InvalidWindow;
            if (ActiveWindow == Event.Window) ActiveWindow = InvalidWindow;
            break;
        default:
            break;
    }
}

void WindowManagerImpl::updateWindowState(WindowRef Window, EGenericWindowState State) noexcept {
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->State = State;
    }
}

void WindowManagerImpl::publishTopic(std::string_view Topic, std::string Payload, WindowRef Sender) noexcept {
    WindowMessage Message{std::string(Topic), std::move(Payload), Sender};
    for (auto const& [Ref, Object] : WindowObjects) {
        (void)Ref;
        if (auto* Obj = static_cast<GenericWindowImpl*>(Object.get())) {
            if (Obj->OnMessage) {
                Obj->OnMessage(Message);
            }
        }
    }
}

void WindowManagerImpl::deliverMessage(WindowRef Target, WindowMessage Message) noexcept {
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Target))) {
        if (Obj->OnMessage) {
            Obj->OnMessage(Message);
        }
    }
}

PlatformError const& WindowManagerImpl::lastError() const noexcept {
    return LastError;
}

WindowRef WindowManagerImpl::findRefByToken(uint64_t Token) const noexcept {
    auto const Found = TokenToRef.find(Token);
    if (Found == TokenToRef.end()) {
        return InvalidWindow;
    }
    return Found->second;
}

uint64_t WindowManagerImpl::findTokenByRef(WindowRef Window) const noexcept {
    uint64_t const *Token = Windows.get(Window);
    return Token ? *Token : 0;
}

void WindowManagerImpl::destroyAllForShutdown() noexcept {
    for (auto const& [Token, Ref] : TokenToRef) {
        (void)Ref;
        Owner.backend()->destroyNativeWindow(Token);
    }
    TokenToRef.clear();
    Windows = HandleTable<uint64_t>{};
    WindowObjects.clear();
    OrderCache.clear();
    FocusedWindow = InvalidWindow;
    ActiveWindow = InvalidWindow;
}

uint64_t WindowManagerImpl::resolveToken(WindowRef Window) const noexcept {
    uint64_t const *Token = Windows.get(Window);
    if (!Token) {
        setError(EStatus::InvalidHandle, "窗口句柄无效(已销毁或从未存在)");
        return 0;
    }
    return *Token;
}

void WindowManagerImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
