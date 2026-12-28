//
// InfraDriver.cpp — 底层启动框架实现(内存/日志/watchdog/任务池/底层UI/RHI)
//
// 每个底层系统一个"初始化 / 关闭"对, 全部幂等: boot() 与 shutdown() 只是
// 按固定顺序(逆序)编排这些分阶段原语; 劫持 main 的开发者可自行组合.
//

#include <infra/launcher/driver/InfraDriver.hpp>

#include <infra/common/Exception.hpp>
#include <infra/eventbus/EventHub.hpp>
#include <infra/launcher/watchdog/WatchdogClient.hpp>
#include <infra/logger/Logger.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/platform/IEventSource.hpp>
#include <infra/platform/PlatformEvent.hpp>
#include <infra/platform/backends/Backends.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <cstdio>
#include <utility>

DECLARE_LOG_CATEGORY(LogDriver, "#4DB6AC");

namespace infra {

InfraDriver::~InfraDriver() {
    shutdown();
}

// ======================= 分阶段初始化(幂等) ==============================

std::expected<void, TaskError> InfraDriver::initializeMemory() {
    if (MemoryReady) {
        return {};   // 幂等; 分配器配置为进程级一次性操作
    }

    AllocatorFacade::configure(AllocatorConfig{});
    // TODO: 从 DriverConfig 解析分配器参数(分片数 / 页保留 / 观测器绑定).
    MemoryReady = true;
    return {};
}

std::expected<void, TaskError> InfraDriver::initializeLogger(DriverConfig const& Config) {
    if (LoggerStarted) {
        return {};   // 幂等
    }

    runtime::Logger::Config LogConfig = runtime::Logger::DefaultConfig;
    LogConfig.FilePath = Config.LogFile;
    LogConfig.MinimumLevel = runtime::levels::Trace;
    if (!runtime::Logger::self().start(LogConfig)) {
        std::fprintf(stderr, "[pictor] 日志系统启动失败\n");
        return std::unexpected(makeScopeFailedError("日志系统启动失败"));
    }
    LoggerStarted = true;
    LOG_INFO(LogDriver, "日志系统就绪(文件: {})", Config.LogFile);
    return {};
}

std::expected<void, TaskError> InfraDriver::startWatchdog() {
    if (WatchdogStarted) {
        return {};   // 幂等; 成败均只尝试一次
    }
    if (!LoggerStarted) {
        // 前置依赖校验: watchdog 的共享日志与 sink 转发都建立在日志系统之上
        return std::unexpected(makeScopeFailedError(
            "watchdog 依赖日志系统: 先调用 initializeLogger"));
    }
    WatchdogStarted = true;

    // watchdog —— 日志就绪后立即拉起(引擎/游戏初始化期间崩溃同样被监控).
    // 失败不阻断启动: 监控是尽力而为服务, 引擎降级运行. 主进程日志经 sink
    // 转发进共享日志(游戏优先的双写协议, 见 infra/launcher/watchdog 模块).
    Watchdog = &pictor::watchdog::WatchdogClient::self();
    if (auto const WatchdogError = Watchdog->start(pictor::watchdog::WatchdogClientConfig{})) {
        LOG_WARNING(LogDriver, "watchdog 启动失败(code={}), 监控降级运行",
                    static_cast<uint32_t>(*WatchdogError));
        Watchdog = nullptr;
    } else {
        WatchdogSinkId = runtime::Logger::self().registerSink(
            [](runtime::Message const& Message, std::string_view Formatted) {
                pictor::watchdog::WatchdogClient::self().forwardLog(Message.LevelPriority,
                                                                    Formatted);
            },
            runtime::LogDestination_t::All);
        LOG_INFO(LogDriver, "watchdog 已启动(共享日志/崩溃快照由 watchdog 进程收尾)");
        if (!Watchdog->isSharedLogOpen()) {
            LOG_WARNING(LogDriver, "共享日志文件打开失败, 崩溃日志镜像不可用");
        }
    }
    return {};
}

std::expected<void, TaskError> InfraDriver::initializeTaskPool(DriverConfig const& Config) {
    if (TaskPool) {
        return {};   // 幂等
    }

    TaskPool = std::make_unique<WorkerPool>(WorkerPoolConfig{
        .WorkerCount              = Config.WorkerCount,   // 0 = 硬件并发
        .EnablePrewarmThreadCache = true,
        .SpinCount                = 64,
    });
    LOG_INFO(LogDriver, "任务线程池就绪(WorkerCount={})",
             Config.WorkerCount == 0 ? "硬件并发" : std::to_string(Config.WorkerCount));
    return {};
}

std::expected<void, TaskError> InfraDriver::initializePlatform(DriverConfig const& Config) {
    if (Application) {
        return {};   // 幂等
    }

    // 底层 UI: 平台后端 + 窗口 + 事件源
    if (auto Result = bootPlatform(Config); !Result) {
        shutdownPlatform();   // 撤销本阶段的半成品(幂等)
        return Result;
    }
    return {};
}

std::expected<void, TaskError> InfraDriver::initializeRhi() {
    if (RhiBooted) {
        return {};
    }
    if (!Application) {
        // 前置依赖校验: RHI 表面来自主窗口的原生句柄
        return std::unexpected(makeScopeFailedError(
            "RHI 依赖底层 UI: 先调用 initializePlatform"));
    }

    // 渲染器: RHI 后端/设备/交换链/帧槽位 + RhiThread
    if (auto Result = bootRhi(); !Result) {
        shutdownRhi();   // 兜底自清理(幂等; RhiSystem::initialize 失败已自撤销)
        return Result;
    }
    return {};
}

// ============================ 全流程 ======================================

std::expected<void, TaskError> InfraDriver::boot(DriverConfig const& Config) {
    if (IsBooted) {
        return {};   // 幂等
    }

    if (auto Result = initializeMemory(); !Result) {
        shutdown();   // 回滚已就绪部分(幂等)
        return Result;
    }
    if (auto Result = initializeLogger(Config); !Result) {
        shutdown();
        return Result;
    }
    if (auto Result = startWatchdog(); !Result) {
        shutdown();
        return Result;
    }
    if (auto Result = initializeTaskPool(Config); !Result) {
        shutdown();
        return Result;
    }
    if (auto Result = initializePlatform(Config); !Result) {
        shutdown();
        return Result;
    }
    if (auto Result = initializeRhi(); !Result) {
        shutdown();
        return Result;
    }

    IsBooted = true;
    LOG_INFO(LogDriver, "infra 初始化完成(内存分配器/日志/watchdog/线程池/底层UI/RHI)");
    return {};
}

// ======================= 分阶段关闭(幂等) =================================

void InfraDriver::shutdownRhi() noexcept {
    // ⑤ RHI: 排空在途帧 → 停 RhiThread → 释放设备/交换链
    if (RhiBooted) {
        if (pictor::rhi::RhiSystem::self().isInitialized()) {
            pictor::rhi::RhiSystem::self().waitForAllFrames();
        }
        pictor::rhi::RhiSystem::self().shutdown();
        RhiBooted = false;
    }
}

void InfraDriver::shutdownPlatform() noexcept {
    // ④ 底层 UI: 停平台后端(窗口随应用关闭销毁)
    if (Application) {
        Application->shutdown();
        Application.reset();
    }
    MainWindow = InvalidWindow;
}

void InfraDriver::shutdownTaskPool() noexcept {
    // ③ 任务线程池
    if (TaskPool) {
        TaskPool->requestStop();
        TaskPool.reset();
    }
}

void InfraDriver::stopWatchdog() noexcept {
    // ②.5 watchdog: 注销日志 sink → GracefulStop 握手(≤500ms), watchdog 收尾退出
    if (!Watchdog) {
        return;
    }
    if (LoggerStarted && WatchdogSinkId != 0) {
        runtime::Logger::self().flush();               // 末批日志仍转发给 watchdog
        (void)runtime::Logger::self().unregisterSink(WatchdogSinkId);
        WatchdogSinkId = 0;
    }
    Watchdog->stop();
    Watchdog = nullptr;
    WatchdogStarted = false;
}

void InfraDriver::shutdownLogger() noexcept {
    // ② 日志系统(收尾, 此后一切输出回到 stderr)
    if (LoggerStarted) {
        LOG_INFO(LogDriver, "底层底座已关闭");
        runtime::Logger::self().stop();
        LoggerStarted = false;
    }
}

void InfraDriver::shutdown() noexcept {
    // 逆序: RHI → 底层 UI → 任务池 → watchdog → 日志(幂等可重入)
    shutdownRhi();
    shutdownPlatform();
    shutdownTaskPool();
    stopWatchdog();
    shutdownLogger();
    IsBooted = false;
}

// ============================ 平台/RHI 明细 ================================

std::expected<void, TaskError> InfraDriver::bootPlatform(DriverConfig const& Config) {
    Application = std::make_unique<GenericApplication>();

    AppInitDescriptor Desc;
    Desc.AppName = Config.Title;
    Desc.Backend = platform::createDefaultBackend();   // Backends.hpp 统一入口(编译期切后端)
    if (!Application->initialize(std::move(Desc))) {
        auto const& Error = Application->lastError();
        return std::unexpected(makeScopeFailedError(
            "平台初始化失败: " + Error.Message));
    }

    WindowDescriptor Window;
    Window.Title = Config.Title;
    Window.Bounds.Width = Config.WindowWidth;
    Window.Bounds.Height = Config.WindowHeight;
    Window.HighDpi = true;
    MainWindow = Application->getWindowManager().createWindow(Window);
    if (MainWindow == InvalidWindow) {
        auto const& Error = Application->getWindowManager().getLastError();
        return std::unexpected(makeScopeFailedError(
            "窗口创建失败: " + Error.Message));
    }

    LOG_INFO(LogDriver, "底层 UI 就绪(SDL3 底座, 主窗口 {}x{})",
             Config.WindowWidth, Config.WindowHeight);
    return {};
}

std::expected<void, TaskError> InfraDriver::bootRhi() {
    auto& WindowManager = Application->getWindowManager();

    NativeWindowHandle const Native = WindowManager.getNativeHandle(MainWindow);
    if (Native.Backend == EBackendKind::Null || !Native.Handle) {
        auto const& Error = WindowManager.getLastError();
        return std::unexpected(makeScopeFailedError(
            "原生窗口句柄不可用: " + Error.Message));
    }

    WindowState const State = WindowManager.getState(MainWindow);
    uint32_t const Width = State.PixelWidth > 0 ? State.PixelWidth : 1280;
    uint32_t const Height = State.PixelHeight > 0 ? State.PixelHeight : 720;

    if (!pictor::rhi::RhiSystem::self().initialize(Native.Handle, Width, Height,
                                                   2 /*frames in flight*/)) {
        return std::unexpected(makeScopeFailedError("RHI 初始化失败(后端/表面不可用)"));
    }
    RhiBooted = true;
    LOG_INFO(LogDriver, "RHI 就绪(RhiThread 已启动, 交换链 {}x{})", Width, Height);
    return {};
}

pictor::rhi::RhiSystem& InfraDriver::getRhi() noexcept {
    return pictor::rhi::RhiSystem::self();
}

// ============================ 帧级服务 ====================================

FrameInputState const& InfraDriver::pollFrameInput() noexcept {
    if (Watchdog) {
        Watchdog->heartbeat();   // 游戏线程心跳(每帧): 时间戳 + epoch 回显
    }
    // 边沿清零: 每次调用只报告本帧新发生的事件
    FrameInput.LeftPressed = false;
    FrameInput.LeftReleased = false;
    FrameInput.RightPressed = false;
    FrameInput.RightReleased = false;
    FrameInput.MouseRelX = 0.0f;
    FrameInput.MouseRelY = 0.0f;
    FrameInput.HasResize = false;
    FrameInput.QuitRequested = false;
    if (!Application) {
        // 无平台底座(headless 工具): 仍排空事件总线(引擎总线可能已创建).
        flushEventBuses();
        return FrameInput;
    }

    auto& WindowManager = Application->getWindowManager();
    // 帧首: ① 跨线程窗口命令 → ② 跨线程延迟任务(B 方案; 两者都在本帧
    // 事件派发前生效, 窗口命令先行保证任务运行在已一致化的窗口状态上).
    WindowManager.executeCommands();
    Application->executeDeferred();

    auto& EventSource = Application->getEventSource();
    EventSource.pump(EPumpPolicy::Poll);
    FrameEvents = EventSource.drain();   // 本帧事件视图(下次 drain 前有效)
    for (PlatformEvent const& Event : FrameEvents) {
        switch (Event.Type) {
            case EEventType::QuitRequested:
            case EEventType::WindowCloseRequested:
                FrameInput.QuitRequested = true;
                break;

            case EEventType::PointerMoved: {
                auto const& Move = Event.pointerMove();
                if (Move.Kind == EPointerKind::Mouse) {
                    FrameInput.MouseX = Move.X;
                    FrameInput.MouseY = Move.Y;
                    FrameInput.MouseRelX += Move.RelativeX;
                    FrameInput.MouseRelY += Move.RelativeY;
                }
                break;
            }

            case EEventType::PointerDown: {
                auto const& Button = Event.pointerButton();
                if (Button.Kind == EPointerKind::Mouse && Button.Button == 1) {
                    FrameInput.MouseX = Button.X;
                    FrameInput.MouseY = Button.Y;
                    FrameInput.LeftPressed = true;
                    FrameInput.LeftHeld = true;
                } else if (Button.Kind == EPointerKind::Mouse && Button.Button == 3) {
                    FrameInput.MouseX = Button.X;
                    FrameInput.MouseY = Button.Y;
                    FrameInput.RightPressed = true;
                    FrameInput.RightHeld = true;
                }
                break;
            }

            case EEventType::PointerUp: {
                auto const& Button = Event.pointerButton();
                if (Button.Kind == EPointerKind::Mouse && Button.Button == 1) {
                    FrameInput.MouseX = Button.X;
                    FrameInput.MouseY = Button.Y;
                    FrameInput.LeftReleased = true;
                    FrameInput.LeftHeld = false;
                } else if (Button.Kind == EPointerKind::Mouse && Button.Button == 3) {
                    FrameInput.MouseX = Button.X;
                    FrameInput.MouseY = Button.Y;
                    FrameInput.RightReleased = true;
                    FrameInput.RightHeld = false;
                }
                break;
            }

            case EEventType::KeyDown: {
                auto const& Key = Event.key();
                setKey(FrameInput.HeldKeys, Key.Key, true);   // 跨帧持久(按住状态)
                break;
            }

            case EEventType::KeyUp: {
                auto const& Key = Event.key();
                setKey(FrameInput.HeldKeys, Key.Key, false);
                break;
            }

            case EEventType::WindowPixelSizeChanged: {
                auto const& Size = Event.windowSize();
                FrameInput.HasResize = true;
                FrameInput.ResizeWidth = static_cast<uint32_t>(Size.Width);
                FrameInput.ResizeHeight = static_cast<uint32_t>(Size.Height);
                break;
            }

            default:
                break;
        }
    }
    // 帧末: ① 结算窗口运动(本帧无后续移动/缩放的窗口派发 MoveEnd/ResizeEnd)
    //      ② 统一析构延迟销毁窗口(事件回调栈内不析构, A 方案 §4).
    WindowManager.finalizeWindowMotion();
    WindowManager.flushDestroyedWindows();
    // ③ 总线唯一释放点: 平台总线(先创建)先派发, 引擎总线随后(创建顺序).
    flushEventBuses();
    return FrameInput;
}

void InfraDriver::flushEventBuses() noexcept {
    // 订阅者回调异常: 吞掉并记录, 剩余延迟事件下一帧继续派发(与
    // executeDeferred 的"单任务异常吞掉并记录"同策略). 无异常构建下
    // catch 体为死代码.
    PICTOR_TRY {
        EventHub::self().flushAll();
    }
    PICTOR_CATCH_ALL {
        LOG_ERROR(LogDriver, "EventBus flushAll 异常(已记录, 事件流继续)");
    }
}

} // namespace infra
