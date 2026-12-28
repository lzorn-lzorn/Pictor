// ApplicationImpl.cpp — 前端核心实现: 后端生命周期 / 回调口 / 生命周期状态.

#include <infra/platform/impl/ApplicationImpl.hpp>

#include <infra/common/Exception.hpp>

#include <cstdio>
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

    // 事件总线接线(owner 线程 = init 调用线程; 初始化期一次性完成).
    // 失败回滚后端并报告(错误模型: 跨后端边界不抛异常).
    PICTOR_TRY {
        EventBus = std::make_unique<PlatformEventBus>();
    }
    PICTOR_CATCH_ALL {
        Desc.Backend->shutdown();
        BackendActive = false;
        setError(EStatus::Error, "平台事件总线接线失败");
        return false;
    }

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
    // 逆序关闭: 呈现面 → 窗口 → 后端 → 事件队列 → 总线接线
    SurfaceManager->destroyAllForShutdown();
    WindowManager->destroyAllForShutdown();
    Desc.Backend->shutdown();
    Queue.clear();
    // 总线拆除: 句柄先析构 → removeBus(契约: 外部订阅句柄已先析构,
    // 即引擎关闭先于平台关闭).
    EventBus.reset();
    // 放弃未执行的延迟任务(此时再执行可能触碰已销毁对象; 投递侧在
    // Lifecycle != Active 时同样拒绝, 两侧配合不留尾巴).
    {
        std::lock_guard Lock(DeferredMutex);
        DeferredBack.clear();
        DeferredFront.clear();
    }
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

// ============================ 跨线程延迟执行通道(B 方案) =====================

void ApplicationImpl::postDeferred(std::function<void()> Task) noexcept {
    if (!Task) {
        return;
    }
    // 未初始化/已关闭: 直接丢弃(与 createWindow 的 NotInitialized 语义一致).
    // Lifecycle 为原子, 关闭竞态窗口内的任务最终在 shutdown 的队列清空中废弃.
    if (Lifecycle.load(std::memory_order_relaxed) != EAppLifecycle::Active) {
        return;
    }
    std::lock_guard Lock(DeferredMutex);
    DeferredBack.push_back(std::move(Task));
}

void ApplicationImpl::executeDeferred() noexcept {
    {
        std::lock_guard Lock(DeferredMutex);
        DeferredFront.swap(DeferredBack);   // 先取走, 锁外执行(长任务不占锁)
    }
    if (DeferredFront.empty()) {
        return;
    }
    for (std::function<void()>& Task : DeferredFront) {
        // 单任务异常吞掉并记录, 其余任务继续. 经 PICTOR_TRY 宏与
        // -fno-exceptions 构建兼容: 该构建下异常不可达, catch 体为死代码
        // 但仍参与编译(HAS_EXCEPTIONS 由 Exception.hpp 按编译期特性判定,
        // 无需外部宏 HAS_EXCEPTION).
        PICTOR_TRY {
            Task();
        }
        PICTOR_CATCH_ALL {
            std::fprintf(stderr, "[platform] 延迟任务异常(已丢弃, 其余任务继续)\n");
        }
    }
    DeferredFront.clear();
}

} // namespace infra::platform
