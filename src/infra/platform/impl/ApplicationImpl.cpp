// ApplicationImpl.cpp — 前端核心实现: 后端生命周期 / 回调口 / 生命周期状态.

#include <infra/platform/impl/ApplicationImpl.hpp>

#include <utility>

namespace infra::platform {

namespace {

/// @brief 从后端失败信息构造错误.
[[nodiscard]] PlatformError backendError(IApplicationBackend const& Backend,
                                         std::string const& What) {
    PlatformError Error;
    Error.Code = EStatus::Error;
    Error.Message = What;
    if (Backend.getBackendError() && *Backend.getBackendError() != '\0') {
        Error.Message += ": ";
        Error.Message += Backend.getBackendError();
    }
    return Error;
}

} // namespace

ApplicationImpl::ApplicationImpl(AppInitDescriptor Desc) noexcept
    : Desc(std::move(Desc)),
      WindowManager(std::make_unique<WindowManagerImpl>(*this)),
      MonitorManager(std::make_unique<MonitorManagerImpl>(*this)),
      EventSource(std::make_unique<EventSourceImpl>(*this)),
      SurfaceManager(std::make_unique<SurfaceManagerImpl>(*this)),
      Services(std::make_unique<ServicesImpl>(*this)),
      FontManager(std::make_unique<FontManagerImpl>(*this)) {
}

ApplicationImpl::~ApplicationImpl() {
    shutdown();
}

bool ApplicationImpl::init() {
    if (BackendActive) {
        return true;
    }
    if (!Desc.Backend) {
        setError(EStatus::InvalidArgument, "未提供平台后端(AppInitDescriptor::Backend 为空)");
        return false;
    }

    BackendContext Ctx;
    Ctx.Poster         = this;
    Ctx.WindowResolver = this;

    if (!Desc.Backend->init(Ctx)) {
        LastError = backendError(*Desc.Backend,
                                 std::string("平台后端初始化失败(") + Desc.Backend->getName() + ")");
        return false;
    }
    BackendActive = true;
    Capabilities  = Desc.Backend->getCapabilities();

    // RHI 呈现面提供者挂接(可空, 引擎可在创建呈现面前再注册)
    SurfaceManager->setSurfaceProvider(Desc.SurfaceProvider);

    // 显示器全量对账: 已有显示器以 MonitorConnected 事件呈现
    MonitorManager->reconcile(true);

    // 字体库基线对账: 记录当前版本号(不产生事件)
    FontManager->reconcile();

    Lifecycle.store(EAppLifecycle::Active, std::memory_order_relaxed);
    return true;
}

void ApplicationImpl::shutdown() noexcept {
    if (!BackendActive) {
        return;
    }
    // 逆序关闭: 呈现面 → 窗口 → 后端 → 事件队列
    SurfaceManager->destroyAllForShutdown();
    WindowManager->destroyAllForShutdown();
    Desc.Backend->shutdown();
    Queue.clear();
    BackendActive = false;
    Lifecycle.store(EAppLifecycle::Inactive, std::memory_order_relaxed);
}

EAppLifecycle ApplicationImpl::getLifecycle() const noexcept {
    return Lifecycle.load(std::memory_order_relaxed);
}

AppCapabilities const& ApplicationImpl::getCapabilities() const noexcept {
    return Capabilities;
}

void ApplicationImpl::setError(EStatus Code, std::string Message) noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

bool ApplicationImpl::post(PlatformEvent Event) noexcept {
    // 生命周期状态由事件流驱动: 前端在投递入口统一维护
    switch (Event.Type) {
        case EEventType::AppActive:
        case EEventType::AppResumed:
            Lifecycle.store(EAppLifecycle::Active, std::memory_order_relaxed);
            break;
        case EEventType::AppInactive:
            Lifecycle.store(EAppLifecycle::Inactive, std::memory_order_relaxed);
            break;
        case EEventType::AppSuspended:
            Lifecycle.store(EAppLifecycle::Suspended, std::memory_order_relaxed);
            break;
        default:
            break;
    }
    // 窗口级事件 → 窗口管理器状态缓存(焦点/显示; 事件来自主线程 pump 路径).
    if (Event.Window != InvalidWindow) {
        WindowManager->observeEvent(Event);
    }
    return Queue.post(std::move(Event));
}

WindowRef ApplicationImpl::resolveWindowToken(uint64_t Token) const noexcept {
    if (Token == 0) {
        return InvalidWindow;
    }
    return WindowManager->findRefByToken(Token);
}

} // namespace infra::platform
