// WindowManagerImpl.cpp — 窗口管理器前端实现: 窗口对象注册表 + 后端转发 +
// 生命周期事件 + Z 序/焦点/激活/关系/命令队列(A 方案 §4).
//
// GenericWindowImpl: 每窗口一个对象(实现 IGenericWindow), 承载状态机、
// 层级/Z 序、关系、Surface 生命周期、窗口间消息与跨线程命令投递, 以及
// 窗口基础能力(标题/几何/最小最大尺寸/可调/最小化/最大化/关闭/边框/
// 透明/焦点/模态/拖动/活动/可见/全屏)的属性存储与后端转发 —— 策略(如
// minimizable=false 拒绝最小化)在前端执行, 视觉(如隐藏按钮)由后端尽力实现.

#include <infra/platform/impl/ApplicationImpl.hpp>

#include <algorithm>
#include <cmath>

namespace infra::platform {

// 窗口对象实现(注册表持有; 后端 token 经 Owner 解析).
class GenericWindowImpl final : public infra::IGenericWindow {
public:
    GenericWindowImpl(WindowManagerImpl& Manager, WindowRef Ref,
                      WindowDescriptor const& Desc)
        : Manager(Manager), Ref(Ref), Relationship(Desc.Relationship),
          ParentRef(Desc.Parent), LayerValue(Desc.Layer), ZOrderValue(Desc.ZOrder),
          Activation(Desc.ActivationPolicy), HitTestable(Desc.HitTestable),
          ChildDefaultPos(Desc.ChildDefaultPosition),
          OwnedDefaultPos(Desc.OwnedDefaultPosition),
          ChildrenLayout(Desc.ChildrenLayout)
    {
        // 属性位集: 每属性 1 bit(位运算读写, 见 WindowAttributes).
        Attrs.set(WindowAttributes::Resizable, Desc.Resizable);
        Attrs.set(WindowAttributes::Minimizable, Desc.Minimizable);
        Attrs.set(WindowAttributes::Maximizable, Desc.Maximizable);
        Attrs.set(WindowAttributes::Closable, Desc.Closable);
        Attrs.set(WindowAttributes::Decorated, Desc.Decorated && !Desc.Borderless);
        Attrs.set(WindowAttributes::Transparent, Desc.Transparent);
        Attrs.set(WindowAttributes::Focusable, Desc.Focusable);
        Attrs.set(WindowAttributes::Modal, Desc.Modal);
        Attrs.set(WindowAttributes::Moveable, Desc.Moveable);
        Attrs.set(WindowAttributes::Active, Desc.Active);
        Attrs.set(WindowAttributes::AlwaysOnTop, Desc.AlwaysOnTop);
        OpacityValue  = Desc.Opacity;
        MinAspectValue = Desc.MinAspect;
        MaxAspectValue = Desc.MaxAspect;
        if (Desc.Modal)
        {
            LayerValue = EWindowLayer::Modal;
        }
    }

    [[nodiscard]] WindowRef ref() const noexcept override { return Ref; }
    [[nodiscard]] EWindowRelationship relationship() const noexcept override { return Relationship; }
    [[nodiscard]] WindowRef parentRef() const noexcept override { return ParentRef; }
    [[nodiscard]] EGenericWindowState state() const noexcept override { return State; }
    [[nodiscard]] bool requestClose() noexcept override {
        if (!Manager.isWindowValid(Ref)) return false;
        if (!Attrs.get(WindowAttributes::Closable)) return false;   // closable=false: 关闭请求被拒绝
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
        (void)Manager.setAlwaysOnTop(Ref, Value);
    }
    [[nodiscard]] bool raise() noexcept override { return Manager.raiseWindow(Ref); }
    [[nodiscard]] bool isFocused() const noexcept override { return Manager.FocusedWindow == Ref; }
    void requestActivation(bool UserGesture) noexcept override {
        (void)Manager.requestActivation(Ref, UserGesture);
    }
    void setFocusPolicy(EFocusPolicy) noexcept override {
        // 策略暂存: 输入路由消费(UI 层经窗口对象查询).
    }

    // ---- 窗口属性(基础能力; 转发管理器 → 后端, 策略字段由管理器维护) ----

    void setTitle(std::string_view Title) noexcept override {
        (void)Manager.setTitle(Ref, Title);
    }
    void setBounds(Rectangle Bounds) noexcept override {
        (void)Manager.setBounds(Ref, Bounds);
    }
    void setPosition(int32_t X, int32_t Y) noexcept override {
        WindowState const StateNow = Manager.getState(Ref);
        (void)Manager.setBounds(Ref, Rectangle{X, Y, StateNow.Bounds.Width, StateNow.Bounds.Height});
    }
    void setSize(uint32_t Width, uint32_t Height) noexcept override {
        WindowState const StateNow = Manager.getState(Ref);
        (void)Manager.setBounds(Ref, Rectangle{StateNow.Bounds.X, StateNow.Bounds.Y,
                                               static_cast<int32_t>(Width),
                                               static_cast<int32_t>(Height)});
    }
    void setMinimumSize(uint32_t Width, uint32_t Height) noexcept override {
        (void)Manager.setMinimumSize(Ref, Width, Height);
    }
    void setMaximumSize(uint32_t Width, uint32_t Height) noexcept override {
        (void)Manager.setMaximumSize(Ref, Width, Height);
    }
    void setResizable(bool Value) noexcept override { (void)Manager.setResizable(Ref, Value); }
    void setMinimizable(bool Value) noexcept override { (void)Manager.setMinimizable(Ref, Value); }
    void setMaximizable(bool Value) noexcept override { (void)Manager.setMaximizable(Ref, Value); }
    void setClosable(bool Value) noexcept override { (void)Manager.setClosable(Ref, Value); }
    void setDecorated(bool Value) noexcept override { (void)Manager.setDecorated(Ref, Value); }
    void setTransparent(bool Value) noexcept override { (void)Manager.setTransparent(Ref, Value); }
    void setFocusable(bool Value) noexcept override { (void)Manager.setFocusable(Ref, Value); }
    void setModal(bool Value) noexcept override { (void)Manager.setModal(Ref, Value); }
    void setMoveable(bool Value) noexcept override { (void)Manager.setMoveable(Ref, Value); }
    void setActive(bool Value) noexcept override { (void)Manager.setActive(Ref, Value); }
    void setVisible(bool Value) noexcept override {
        (void)(Value ? Manager.showWindow(Ref) : Manager.hideWindow(Ref));
    }
    void setFullscreen(bool Value) noexcept override {
        (void)Manager.setFullscreen(Ref, Value ? EFullscreenMode::Borderless
                                               : EFullscreenMode::Windowed,
                                    InvalidMonitor);
    }
    [[nodiscard]] WindowAttributes attributes() const noexcept override {
        WindowAttributes A = Attrs;
        // Fullscreen 是运行时状态(查询后端), 不落属性存储, 读取时填充.
        A.set(WindowAttributes::Fullscreen, Manager.getState(Ref).Fullscreen);
        return A;
    }

    // ---- 窗口属性(数据型, 不进位集) ----

    void setOpacity(float Value) noexcept override { (void)Manager.setOpacity(Ref, Value); }
    [[nodiscard]] float opacity() const noexcept override { return OpacityValue; }
    void setAspectRatio(float Min, float Max) noexcept override {
        (void)Manager.setAspectRatio(Ref, Min, Max);
    }
    [[nodiscard]] std::pair<float, float> aspectRatio() const noexcept override {
        return {MinAspectValue, MaxAspectValue};
    }
    void setWindowIcon(uint32_t Width, uint32_t Height,
                       std::span<uint8_t const> Rgba) noexcept override {
        (void)Manager.setWindowIcon(Ref, Width, Height, Rgba);
    }
    void setWindowShape(uint32_t Width, uint32_t Height,
                        std::span<uint8_t const> Alpha) noexcept override {
        (void)Manager.setWindowShape(Ref, Width, Height, Alpha);
    }
    void setTaskbarProgress(float Progress) noexcept override {
        (void)Manager.setTaskbarProgress(Ref, Progress);
    }

    // ---- 输入抓取/光标限制 ----

    void setMouseGrab(bool Value) noexcept override { (void)Manager.setMouseGrab(Ref, Value); }
    void setKeyboardGrab(bool Value) noexcept override { (void)Manager.setKeyboardGrab(Ref, Value); }
    void setRelativeMouseMode(bool Value) noexcept override {
        (void)Manager.setRelativeMouseMode(Ref, Value);
    }
    void setMouseRect(int32_t X, int32_t Y, uint32_t Width, uint32_t Height) noexcept override {
        (void)Manager.setMouseRect(Ref, X, Y, Width, Height);
    }

    // ---- 面板/穿透/外观 ----

    void setNoActivate(bool Value) noexcept override { (void)Manager.setNoActivate(Ref, Value); }
    void setClickThrough(bool Value) noexcept override { (void)Manager.setClickThrough(Ref, Value); }
    void setDarkTitlebar(bool Value) noexcept override { (void)Manager.setDarkTitlebar(Ref, Value); }

    // ---- 命中测试区域 ----

    void setHitTestable(bool Value) noexcept override { (void)Manager.setHitTestable(Ref, Value); }
    void setHitTestArea(WindowHitTestArea Area) noexcept override {
        (void)Manager.setHitTestArea(Ref, std::move(Area));
    }
    [[nodiscard]] WindowHitTestArea const& hitTestArea() const noexcept override {
        return HitTestAreaValue;
    }

    // ---- 显示器 ----

    void setMonitor(MonitorRef Monitor) noexcept override { (void)Manager.setMonitor(Ref, Monitor); }

    // ---- 窗口级事件 ----

    void setWindowEventHandler(WindowEventHandler Handler) override {
        EventHandler = std::move(Handler);
    }

    // ---- 子窗口关系 ----

    [[nodiscard]] std::span<IGenericWindow* const> children() const noexcept override {
        return ChildrenList;
    }
    [[nodiscard]] std::span<IGenericWindow* const> ownedWindows() const noexcept override {
        return OwnedList;
    }
    void setChildDefaultPosition(int32_t X, int32_t Y) noexcept override {
        ChildDefaultPos = Vec2i{X, Y};
    }
    void setOwnedDefaultPosition(int32_t X, int32_t Y) noexcept override {
        OwnedDefaultPos = Vec2i{X, Y};
    }
    void setChildrenLayout(EChildrenLayout Layout) noexcept override {
        ChildrenLayout = Layout;
    }
    [[nodiscard]] EChildrenLayout childrenLayout() const noexcept override {
        return ChildrenLayout;
    }

    // ---- Surface 封装 ----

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

    // ---- 窗口间通信 ----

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

    // ---- 属性位集(策略在前端; 视觉经后端尽力实现) ----
    WindowAttributes Attrs;
    // ---- 数据型属性(不进位集) ----
    float OpacityValue{1.0f};
    float MinAspectValue{0.0f};
    float MaxAspectValue{0.0f};
    WindowHitTestArea HitTestAreaValue;
    float TaskbarProgressValue{-1.0f};
    // 交互式移动/缩放进行中(合成 MoveBegin/End, ResizeBegin/End).
    bool MoveMotion{false};
    bool ResizeMotion{false};

    // ---- 子窗口 ----
    Vec2i ChildDefaultPos{};
    Vec2i OwnedDefaultPos{};
    EChildrenLayout ChildrenLayout{EChildrenLayout::DontCare};
    std::vector<IGenericWindow*> ChildrenList;   // Child 关系, 创建序
    std::vector<IGenericWindow*> OwnedList;      // Owned 关系, 创建序

    IGenericWindow::MessageHandler OnMessage;
    IGenericWindow::CloseHandler CloseHandler;
    IGenericWindow::WindowEventHandler EventHandler;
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

    // 子窗口布局: Child/Owned 且未显式给位置 → 由父窗口布局规则决定初始
    // 几何(子窗口管理在窗口管理器, 上层无需自行计算).
    WindowDescriptor Native = Desc;
    if (Desc.Relationship != EWindowRelationship::Top && Desc.Parent != InvalidWindow &&
        Desc.UseDefaultPosition)
    {
        if (IGenericWindow* ParentObj = findWindow(Desc.Parent)) {
            Native.Bounds = layoutChildBounds(ParentObj, Desc.Relationship,
                                              Desc.Bounds.Width, Desc.Bounds.Height);
            Native.UseDefaultPosition = false;   // 布局已给出显式位置
        }
    }

    IApplicationBackend *Backend = Owner.backend();
    uint64_t const Token = Owner.allocateWindowToken();
    if (!Backend->createNativeWindow(Token, Native)) {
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
    auto Object = std::make_unique<GenericWindowImpl>(*this, Ref, Desc);
    WindowObjects.emplace(Ref, std::move(Object));
    if (Desc.Relationship == EWindowRelationship::Owned && Desc.Parent != InvalidWindow) {
        enforceOwnedZOrder(Desc.Parent);   // 入表后强制(此前为创建前调用, 首次不生效)
    }
    // 关系注册: 子窗口/被持有窗口列表由窗口管理器维护(父窗口对象可见).
    if (Desc.Relationship != EWindowRelationship::Top && Desc.Parent != InvalidWindow) {
        auto* ParentObj = static_cast<GenericWindowImpl*>(findWindow(Desc.Parent));
        auto* ChildObj  = static_cast<GenericWindowImpl*>(WindowObjects[Ref].get());
        if (ParentObj && ChildObj) {
            (Desc.Relationship == EWindowRelationship::Child
                 ? ParentObj->ChildrenList
                 : ParentObj->OwnedList)
                .push_back(ChildObj);
        }
    }
    rebuildOrder();

    PlatformEvent Event;
    Event.Type   = EEventType::WindowCreated;
    Event.Window = Ref;
    (void)Owner.post(std::move(Event));
    // on_open: 创建完成后同步派发窗口级事件(主线程创建路径).
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Ref))) {
        if (Obj->EventHandler) {
            Obj->EventHandler(WindowEventData{EGenericWindowEvent::Opened, Native.Bounds, {}});
        }
    }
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
    // 摘除关系 + on_closed/on_destroy(销毁前派发; 对象随后析构).
    if (auto ObjIt = WindowObjects.find(Window); ObjIt != WindowObjects.end()) {
        auto* Obj = static_cast<GenericWindowImpl*>(ObjIt->second.get());
        if (Obj->ParentRef != InvalidWindow) {
            if (auto* ParentObj = static_cast<GenericWindowImpl*>(findWindow(Obj->ParentRef))) {
                std::erase(ParentObj->ChildrenList, Obj);
                std::erase(ParentObj->OwnedList, Obj);
            }
        }
        if (Obj->EventHandler) {
            Obj->EventHandler(WindowEventData{EGenericWindowEvent::Closed, {}, {}});
            Obj->EventHandler(WindowEventData{EGenericWindowEvent::Destroyed, {}, {}});
        }
    }
    WindowObjects.erase(Window);
    Owner.backend()->destroyNativeWindow(Token);
    Windows.erase(Window);
    TokenToRef.erase(Token);
    if (FocusedWindow == Window) FocusedWindow = InvalidWindow;
    if (ActiveWindow == Window) ActiveWindow = InvalidWindow;
    if (DragWindow == Window) DragWindow = InvalidWindow;
    rebuildOrder();

    PlatformEvent Event;
    Event.Type   = EEventType::WindowDestroyed;
    Event.Window = Window;
    (void)Owner.post(std::move(Event));
    return true;
}

void WindowManagerImpl::destroyCascade(WindowRef Window) noexcept {
    auto ObjIt = WindowObjects.find(Window);
    if (ObjIt == WindowObjects.end()) {
        return;
    }
    auto* Obj = static_cast<GenericWindowImpl*>(ObjIt->second.get());
    std::vector<WindowRef> Dependents;
    for (IGenericWindow* Child : Obj->ChildrenList) {
        Dependents.push_back(Child->ref());
    }
    for (IGenericWindow* Owned : Obj->OwnedList) {
        Dependents.push_back(Owned->ref());
    }
    for (WindowRef Dependent : Dependents) {
        if (isWindowValid(Dependent)) {
            (void)destroyWindow(Dependent);
        }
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
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Resizable, Resizable);
    }
    return Owner.backend()->setNativeWindowResizable(Token, Resizable);
}

bool WindowManagerImpl::setMinimizable(WindowRef Window, bool Minimizable) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setMinimizable: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Minimizable, Minimizable);
    }
    // 视觉按钮开关为后端尽力实现(无能力时返回 false, 策略仍生效).
    (void)Owner.backend()->setNativeWindowMinimizable(resolveToken(Window), Minimizable);
    return true;
}

bool WindowManagerImpl::setMaximizable(WindowRef Window, bool Maximizable) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setMaximizable: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Maximizable, Maximizable);
    }
    (void)Owner.backend()->setNativeWindowMaximizable(resolveToken(Window), Maximizable);
    return true;
}

bool WindowManagerImpl::setClosable(WindowRef Window, bool Closable) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setClosable: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Closable, Closable);
    }
    (void)Owner.backend()->setNativeWindowClosable(resolveToken(Window), Closable);
    return true;
}

bool WindowManagerImpl::setDecorated(WindowRef Window, bool Decorated) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Decorated, Decorated);
    }
    return Owner.backend()->setNativeWindowDecorated(Token, Decorated);
}

bool WindowManagerImpl::setTransparent(WindowRef Window, bool Transparent) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    // 透明窗口多数平台仅创建期可设; 后端拒绝时如实返回(属性不落盘).
    if (Owner.backend()->setNativeWindowTransparent(Token, Transparent)) {
        if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
            Obj->Attrs.set(WindowAttributes::Transparent, Transparent);
        }
        return true;
    }
    return false;
}

bool WindowManagerImpl::setFocusable(WindowRef Window, bool Focusable) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Focusable, Focusable);
    }
    return Owner.backend()->setNativeWindowFocusable(Token, Focusable);
}

bool WindowManagerImpl::setModal(WindowRef Window, bool Modal) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setModal: 窗口句柄无效");
        return false;
    }
    auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window));
    if (!Obj) {
        return false;
    }
    Obj->Attrs.set(WindowAttributes::Modal, Modal);
    (void)Owner.backend()->setNativeWindowModal(resolveToken(Window), Modal);
    // 模态窗口层级升至 Modal(阻塞低层激活, §A4); 取消时按置顶恢复.
    Obj->LayerValue = Modal ? EWindowLayer::Modal
                            : (Obj->Attrs.get(WindowAttributes::AlwaysOnTop)
                                   ? EWindowLayer::Top
                                   : EWindowLayer::Normal);
    rebuildOrder();
    return true;
}

bool WindowManagerImpl::setMoveable(WindowRef Window, bool Moveable) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setMoveable: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Moveable, Moveable);   // 拖动为前端机制(beginInteractiveMove), 无需后端原语
    }
    return true;
}

bool WindowManagerImpl::setActive(WindowRef Window, bool Active) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setActive: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::Active, Active);   // 命中测试过滤(windowFromPoint)
    }
    return true;
}

// ============================ 数据型窗口属性 ================================

bool WindowManagerImpl::setOpacity(WindowRef Window, float Opacity) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    float const Clamped = std::clamp(Opacity, 0.0f, 1.0f);
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->OpacityValue = Clamped;
    }
    return Owner.backend()->setNativeWindowOpacity(Token, Clamped);
}

bool WindowManagerImpl::setAspectRatio(WindowRef Window, float MinAspect, float MaxAspect) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (MinAspect > 0.0f && MaxAspect > 0.0f && MinAspect > MaxAspect) {
        setError(EStatus::InvalidArgument, "setAspectRatio: MinAspect 须 <= MaxAspect");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->MinAspectValue = MinAspect;
        Obj->MaxAspectValue = MaxAspect;
    }
    return Owner.backend()->setNativeWindowAspectRatio(Token, MinAspect, MaxAspect);
}

bool WindowManagerImpl::setWindowIcon(WindowRef Window, uint32_t Width, uint32_t Height,
                                      std::span<uint8_t const> Rgba) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowIcon(Token, Width, Height, Rgba);
}

bool WindowManagerImpl::setWindowShape(WindowRef Window, uint32_t Width, uint32_t Height,
                                       std::span<uint8_t const> Alpha) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowShape(Token, Width, Height, Alpha);
}

bool WindowManagerImpl::setTaskbarProgress(WindowRef Window, float Progress) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setTaskbarProgress: 窗口句柄无效");
        return false;
    }
    float const Stored = Progress < 0.0f ? -1.0f : std::clamp(Progress, 0.0f, 1.0f);
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->TaskbarProgressValue = Stored;
    }
    // 平台尽力实现(无能力后端返回 false, 属性仍记录).
    (void)Owner.backend()->setNativeWindowTaskbarProgress(resolveToken(Window), Stored);
    return true;
}

// ============================ 输入抓取/光标限制 =============================

bool WindowManagerImpl::setMouseGrab(WindowRef Window, bool MouseGrab) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::MouseGrab, MouseGrab);
    }
    return Owner.backend()->setNativeWindowMouseGrab(Token, MouseGrab);
}

bool WindowManagerImpl::setKeyboardGrab(WindowRef Window, bool KeyboardGrab) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::KeyboardGrab, KeyboardGrab);
    }
    return Owner.backend()->setNativeWindowKeyboardGrab(Token, KeyboardGrab);
}

bool WindowManagerImpl::setRelativeMouseMode(WindowRef Window, bool Enabled) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::RelativeMouse, Enabled);
    }
    return Owner.backend()->setNativeWindowRelativeMouseMode(Token, Enabled);
}

bool WindowManagerImpl::setMouseRect(WindowRef Window, int32_t X, int32_t Y,
                                     uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowMouseRect(
        Token, Rectangle{X, Y, static_cast<int32_t>(Width), static_cast<int32_t>(Height)});
}

// ============================ 面板/穿透/外观 ================================

bool WindowManagerImpl::setNoActivate(WindowRef Window, bool NoActivate) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setNoActivate: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::NoActivate, NoActivate);   // 激活仲裁拒绝
    }
    return true;
}

bool WindowManagerImpl::setClickThrough(WindowRef Window, bool ClickThrough) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setClickThrough: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::ClickThrough, ClickThrough);   // 命中测试跳过
    }
    return true;
}

bool WindowManagerImpl::setDarkTitlebar(WindowRef Window, bool DarkTitlebar) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setDarkTitlebar: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->Attrs.set(WindowAttributes::DarkTitlebar, DarkTitlebar);
    }
    // 视觉由平台尽力实现(无能力后端返回 false, 属性仍生效).
    (void)Owner.backend()->setNativeWindowDarkTitlebar(resolveToken(Window), DarkTitlebar);
    return true;
}

// ============================ 命中测试区域 ==================================

bool WindowManagerImpl::setHitTestable(WindowRef Window, bool HitTestable) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setHitTestable: 窗口句柄无效");
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->HitTestable = HitTestable;
    }
    return true;
}

bool WindowManagerImpl::setHitTestArea(WindowRef Window, WindowHitTestArea Area) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
        Obj->HitTestAreaValue = Area;
    }
    // 后端安装原生 hit-test 回调(尽力; 前端 hitTestWindow 始终可用).
    (void)Owner.backend()->setNativeWindowHitTest(Token, Area);
    return true;
}

EWindowHitZone WindowManagerImpl::hitTestWindow(WindowRef Window,
                                                int32_t X, int32_t Y) const noexcept {
    auto const ObjIt = WindowObjects.find(Window);
    if (ObjIt == WindowObjects.end()) {
        return EWindowHitZone::Normal;
    }
    auto* Obj = static_cast<GenericWindowImpl const*>(ObjIt->second.get());
    WindowHitTestArea const& Area = Obj->HitTestAreaValue;
    if (Area.DragAreas.empty() && Area.ResizeBorder == 0) {
        return EWindowHitZone::Normal;   // 未设置 = 整个窗口普通区域
    }
    for (Rectangle const& DragArea : Area.DragAreas) {
        if (DragArea.contains(X, Y)) {
            return EWindowHitZone::Draggable;
        }
    }
    if (Area.ResizeBorder > 0) {
        WindowState const State = getState(Window);
        int64_t const W = State.Bounds.Width;
        int64_t const H = State.Bounds.Height;
        int64_t const B = Area.ResizeBorder;
        bool const OnLeft   = X < B;
        bool const OnRight  = X >= W - B;
        bool const OnTop    = Y < B;
        bool const OnBottom = Y >= H - B;
        if (OnLeft && OnTop)          return EWindowHitZone::ResizeTopLeft;
        if (OnRight && OnTop)         return EWindowHitZone::ResizeTopRight;
        if (OnLeft && OnBottom)       return EWindowHitZone::ResizeBottomLeft;
        if (OnRight && OnBottom)      return EWindowHitZone::ResizeBottomRight;
        if (OnTop)                    return EWindowHitZone::ResizeTop;
        if (OnBottom)                 return EWindowHitZone::ResizeBottom;
        if (OnLeft)                   return EWindowHitZone::ResizeLeft;
        if (OnRight)                  return EWindowHitZone::ResizeRight;
    }
    return EWindowHitZone::Normal;
}

// ============================ 显示器 =========================================

bool WindowManagerImpl::setMonitor(WindowRef Window, MonitorRef Monitor) noexcept {
    LastError = {};
    if (!isWindowValid(Window)) {
        setError(EStatus::InvalidHandle, "setMonitor: 窗口句柄无效");
        return false;
    }
    MonitorProperties const Props = Owner.monitorManager().getProperties(Monitor);
    if (Props.Bounds.isEmpty()) {
        setError(EStatus::InvalidHandle, "setMonitor: 显示器句柄无效");
        return false;
    }
    WindowState const State = getState(Window);
    // 移到目标显示器工作区左上(保持尺寸); 平台无关实现.
    Rectangle const Work = Props.WorkArea.isEmpty() ? Props.Bounds : Props.WorkArea;
    return setBounds(Window, Rectangle{Work.X, Work.Y,
                                       State.Bounds.Width, State.Bounds.Height});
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
            Obj->Attrs.set(WindowAttributes::AlwaysOnTop, AlwaysOnTop);
            Obj->LayerValue = AlwaysOnTop
                                  ? EWindowLayer::Top
                                  : (Obj->Attrs.get(WindowAttributes::Modal)
                                         ? EWindowLayer::Modal
                                         : EWindowLayer::Normal);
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
    bool const Ok = Owner.backend()->setNativeWindowFullscreen(Token, Mode, MonitorToken);
    if (Ok) {
        if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window))) {
            if (Obj->EventHandler) {
                Obj->EventHandler(WindowEventData{EGenericWindowEvent::FullscreenChange, {}, {}});
            }
        }
    }
    return Ok;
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
    // 策略: minimizable=false 的窗口拒绝最小化(命令与系统按钮一致).
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window));
        Obj && !Obj->Attrs.get(WindowAttributes::Minimizable))
    {
        setError(EStatus::Unsupported, "minimizeWindow: 窗口不可最小化(minimizable=false)");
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
    // 策略: maximizable=false 的窗口拒绝最大化.
    if (auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window));
        Obj && !Obj->Attrs.get(WindowAttributes::Maximizable))
    {
        setError(EStatus::Unsupported, "maximizeWindow: 窗口不可最大化(maximizable=false)");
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
    // 不激活面板: 接收输入但不激活(点击也不抢占焦点).
    if (Obj->Attrs.get(WindowAttributes::NoActivate)) {
        return false;
    }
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
        if (!Impl->HitTestable || !Impl->Attrs.get(WindowAttributes::Active) ||
            Impl->Attrs.get(WindowAttributes::ClickThrough) ||
            Impl->State == EGenericWindowState::Hidden ||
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
    auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Event.Window));
    auto Fire = [&](EGenericWindowEvent Kind, WindowEventData Data = {}) {
        if (Obj && Obj->EventHandler) {
            Data.Event = Kind;
            Obj->EventHandler(Data);
        }
    };
    switch (Event.Type) {
        case EEventType::WindowFocusGained:
            FocusedWindow = Event.Window;
            Fire(EGenericWindowEvent::FocusGained);
            break;
        case EEventType::WindowFocusLost:
            if (FocusedWindow == Event.Window) FocusedWindow = InvalidWindow;
            Fire(EGenericWindowEvent::FocusLost);
            break;
        case EEventType::WindowShown:
            updateWindowState(Event.Window, EGenericWindowState::Shown);
            Fire(EGenericWindowEvent::Shown);
            break;
        case EEventType::WindowHidden:
            updateWindowState(Event.Window, EGenericWindowState::Hidden);
            Fire(EGenericWindowEvent::Hidden);
            break;
        case EEventType::WindowMinimized:
            updateWindowState(Event.Window, EGenericWindowState::Minimized);
            Fire(EGenericWindowEvent::Minimized);
            break;
        case EEventType::WindowMaximized:
            updateWindowState(Event.Window, EGenericWindowState::Maximized);
            Fire(EGenericWindowEvent::Maximized);
            break;
        case EEventType::WindowRestored:
            updateWindowState(Event.Window, EGenericWindowState::Shown);
            Fire(EGenericWindowEvent::Restored);
            break;
        case EEventType::WindowMoved: {
            WindowState const StateNow = getState(Event.Window);
            WindowEventData Data{EGenericWindowEvent::Moved, StateNow.Bounds, {}};
            // 合成交互式移动开始边界(首个 Moved; End 由帧末 finalizeWindowMotion 派发).
            if (Obj && !Obj->MoveMotion) {
                Obj->MoveMotion = true;
                Fire(EGenericWindowEvent::MoveBegin,
                     WindowEventData{EGenericWindowEvent::MoveBegin, StateNow.Bounds, {}});
            }
            Fire(EGenericWindowEvent::Moved, std::move(Data));
            break;
        }
        case EEventType::WindowResized: {
            WindowState const StateNow = getState(Event.Window);
            WindowEventData Data{EGenericWindowEvent::Resized, StateNow.Bounds, {}};
            // 合成交互式缩放开始边界(首个 Resized).
            if (Obj && !Obj->ResizeMotion) {
                Obj->ResizeMotion = true;
                Fire(EGenericWindowEvent::ResizeBegin,
                     WindowEventData{EGenericWindowEvent::ResizeBegin, StateNow.Bounds, {}});
            }
            Fire(EGenericWindowEvent::Resized, std::move(Data));
            break;
        }
        case EEventType::DropFile: {
            WindowEventData Data;
            Data.Files = Event.drop().Files;
            Fire(EGenericWindowEvent::DropFile, std::move(Data));
            break;
        }
        case EEventType::WindowEntered:
            Fire(EGenericWindowEvent::Entered);
            break;
        case EEventType::WindowLeft:
            Fire(EGenericWindowEvent::Left);
            break;
        case EEventType::WindowPixelSizeChanged: {
            WindowEventData Data;
            auto const& Size = Event.windowSize();
            Data.PixelWidth  = static_cast<uint32_t>(Size.Width > 0 ? Size.Width : 0);
            Data.PixelHeight = static_cast<uint32_t>(Size.Height > 0 ? Size.Height : 0);
            Fire(EGenericWindowEvent::PixelSizeChanged, std::move(Data));
            break;
        }
        case EEventType::WindowDpiChanged: {
            WindowEventData Data;
            Data.DpiScale = Event.windowDpi().Scale;
            Fire(EGenericWindowEvent::DpiChanged, std::move(Data));
            break;
        }
        case EEventType::SafeAreaChanged: {
            WindowEventData Data;
            Data.Insets = Event.safeArea().Insets;
            Fire(EGenericWindowEvent::SafeAreaChanged, std::move(Data));
            break;
        }
        case EEventType::KeyboardInsetsChanged: {
            WindowEventData Data;
            KeyboardInsets const& K = Event.keyboardInsets().Insets;
            Data.Insets = SafeAreaInsets{K.Top, K.Left, K.Bottom, K.Right};
            Fire(EGenericWindowEvent::KeyboardInsetsChanged, std::move(Data));
            break;
        }
        case EEventType::WindowCloseRequested:
            Fire(EGenericWindowEvent::CloseRequested);
            break;
        case EEventType::WindowDestroyed:
            if (FocusedWindow == Event.Window) FocusedWindow = InvalidWindow;
            if (ActiveWindow == Event.Window) ActiveWindow = InvalidWindow;
            break;
        default:
            break;
    }
}

// ============================ 交互式拖动(moveable) ==========================

bool WindowManagerImpl::beginInteractiveMove(WindowRef Window, int32_t GrabX, int32_t GrabY) noexcept {
    LastError = {};
    auto* Obj = static_cast<GenericWindowImpl*>(findWindow(Window));
    if (!Obj || !Obj->Attrs.get(WindowAttributes::Moveable)) {
        setError(EStatus::Unsupported, "beginInteractiveMove: 窗口无效或 moveable=false");
        return false;
    }
    DragWindow = Window;
    DragGrabX  = GrabX;
    DragGrabY  = GrabY;
    WindowState const StateNow = getState(Window);
    DragStartX = StateNow.Bounds.X;
    DragStartY = StateNow.Bounds.Y;
    DragWidth  = StateNow.Bounds.Width;
    DragHeight = StateNow.Bounds.Height;
    return true;
}

bool WindowManagerImpl::updateInteractiveMove(int32_t X, int32_t Y) noexcept {
    LastError = {};
    if (DragWindow == InvalidWindow) {
        return false;
    }
    return setBounds(DragWindow, Rectangle{DragStartX + (X - DragGrabX),
                                           DragStartY + (Y - DragGrabY),
                                           DragWidth, DragHeight});
}

void WindowManagerImpl::endInteractiveMove() noexcept {
    DragWindow = InvalidWindow;
}

WindowRef WindowManagerImpl::interactiveMoveWindow() const noexcept {
    return DragWindow;
}

// ============================ 子窗口布局 =====================================

Rectangle WindowManagerImpl::layoutChildBounds(IGenericWindow const* Parent,
                                               EWindowRelationship Relationship,
                                               int32_t Width, int32_t Height) noexcept {
    auto* ParentObj = static_cast<GenericWindowImpl const*>(Parent);
    if (!ParentObj) {
        return Rectangle{0, 0, Width, Height};
    }
    WindowState const ParentState = getState(Parent->ref());
    Rectangle const P = ParentState.Bounds;
    int32_t const W = Width > 0 ? Width : 320;
    int32_t const H = Height > 0 ? Height : 200;

    // Owned: 恒用 owned-default-position(相对宿主左上角).
    if (Relationship == EWindowRelationship::Owned) {
        return Rectangle{P.X + ParentObj->OwnedDefaultPos.x(),
                         P.Y + ParentObj->OwnedDefaultPos.y(), W, H};
    }

    // 上一个被创建子窗口(布局锚点); 无前序子窗口时以父窗口边缘为锚.
    auto const PrevX = [&]() -> int32_t {
        if (!ParentObj->ChildrenList.empty()) {
            return getState(ParentObj->ChildrenList.back()->ref()).Bounds.X;
        }
        return P.X;
    };
    auto const PrevY = [&]() -> int32_t {
        if (!ParentObj->ChildrenList.empty()) {
            return getState(ParentObj->ChildrenList.back()->ref()).Bounds.Y;
        }
        return P.Y;
    };
    auto const PrevRight = [&]() -> int32_t {
        if (!ParentObj->ChildrenList.empty()) {
            Rectangle const Prev = getState(ParentObj->ChildrenList.back()->ref()).Bounds;
            return Prev.X + Prev.Width;
        }
        return P.X + P.Width;
    };
    auto const PrevBottom = [&]() -> int32_t {
        if (!ParentObj->ChildrenList.empty()) {
            Rectangle const Prev = getState(ParentObj->ChildrenList.back()->ref()).Bounds;
            return Prev.Y + Prev.Height;
        }
        return P.Y + P.Height;
    };

    switch (ParentObj->ChildrenLayout) {
        case EChildrenLayout::None:
        case EChildrenLayout::DontCare:
            // None/DontCare: 就放在 child-default-position(相对父窗口左上角).
            return Rectangle{P.X + ParentObj->ChildDefaultPos.x(),
                             P.Y + ParentObj->ChildDefaultPos.y(), W, H};
        case EChildrenLayout::FlexHorizontalLeft:
            // 放在上一个被创建子窗口的左边(首个: 父窗口左边); size.y = 父窗口.
            return Rectangle{PrevX() - W, P.Y, W, P.Height > 0 ? P.Height : H};
        case EChildrenLayout::FlexHorizontalRight:
            // 放在上一个被创建子窗口的右边(首个: 父窗口右边); size.y = 父窗口.
            return Rectangle{PrevRight(), P.Y, W, P.Height > 0 ? P.Height : H};
        case EChildrenLayout::FlexVerticalTop:
            // 放在上一个被创建子窗口的上面(首个: 父窗口上边); size.x = 父窗口.
            return Rectangle{P.X, PrevY() - H, P.Width > 0 ? P.Width : W, H};
        case EChildrenLayout::FlexVerticalBottom:
            // 放在上一个被创建子窗口的下面(首个: 父窗口下边); size.x = 父窗口.
            return Rectangle{P.X, PrevBottom(), P.Width > 0 ? P.Width : W, H};
        case EChildrenLayout::TilingHorizontalLeft:
        case EChildrenLayout::TilingHorizontalRight:
        case EChildrenLayout::TilingVerticalTop:
        case EChildrenLayout::TilingVerticalBottom: {
            // 网格: 行列数取 ceil(sqrt(N)), 格子恰好铺满父窗口大小, 永不被裁剪.
            int32_t const Count = static_cast<int32_t>(ParentObj->ChildrenList.size()) + 1;
            int32_t const Rows  = static_cast<int32_t>(std::ceil(std::sqrt(
                                       static_cast<double>(Count > 0 ? Count : 1))));
            int32_t const Cols  = (Count + Rows - 1) / (Rows > 0 ? Rows : 1);
            int32_t const CellW = (P.Width > 0 ? P.Width : W) / (Cols > 0 ? Cols : 1);
            int32_t const CellH = (P.Height > 0 ? P.Height : H) / (Rows > 0 ? Rows : 1);
            int32_t const StepW = CellW > 0 ? CellW : 1;
            int32_t const StepH = CellH > 0 ? CellH : 1;
            int32_t const Index = Count - 1;
            switch (ParentObj->ChildrenLayout) {
                case EChildrenLayout::TilingHorizontalLeft: {
                    // 水平向左延伸, 一行排满后换行(行主序).
                    int32_t const Col = Index % Cols, Row = Index / Cols;
                    return Rectangle{P.X - (Col + 1) * StepW, P.Y + Row * StepH, CellW, CellH};
                }
                case EChildrenLayout::TilingHorizontalRight: {
                    int32_t const Col = Index % Cols, Row = Index / Cols;
                    return Rectangle{P.X + P.Width + Col * StepW, P.Y + Row * StepH, CellW, CellH};
                }
                case EChildrenLayout::TilingVerticalTop: {
                    // 垂直向上延伸, 一列排满后换列(列主序).
                    int32_t const Row = Index % Rows, Col = Index / Rows;
                    return Rectangle{P.X + Col * StepW, P.Y - (Row + 1) * StepH, CellW, CellH};
                }
                case EChildrenLayout::TilingVerticalBottom: {
                    int32_t const Row = Index % Rows, Col = Index / Rows;
                    return Rectangle{P.X + Col * StepW, P.Y + P.Height + Row * StepH, CellW, CellH};
                }
                default:
                    break;
            }
            break;
        }
    }
    return Rectangle{P.X + ParentObj->ChildDefaultPos.x(),
                     P.Y + ParentObj->ChildDefaultPos.y(), W, H};
}

void WindowManagerImpl::finalizeWindowMotion() noexcept {
    // 帧末结算: 本帧无后续移动/缩放事件的窗口 → 派发 MoveEnd/ResizeEnd
    // (合成交互式移动/缩放结束边界; 驱动每帧在事件派发后调用).
    for (auto const& [Ref, Object] : WindowObjects) {
        (void)Ref;
        auto* Obj = static_cast<GenericWindowImpl*>(Object.get());
        if (Obj->MoveMotion && Obj->EventHandler) {
            Obj->EventHandler(WindowEventData{EGenericWindowEvent::MoveEnd, {}, {}});
        }
        if (Obj->ResizeMotion && Obj->EventHandler) {
            Obj->EventHandler(WindowEventData{EGenericWindowEvent::ResizeEnd, {}, {}});
        }
        Obj->MoveMotion = false;
        Obj->ResizeMotion = false;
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

PlatformError const& WindowManagerImpl::getLastError() const noexcept {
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
