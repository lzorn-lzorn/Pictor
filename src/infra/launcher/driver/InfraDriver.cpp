//
// InfraDriver.cpp — 底层启动框架实现(内存/日志/任务池/窗口/RHI)
//

#include <infra/launcher/driver/InfraDriver.hpp>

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

std::expected<void, TaskError> InfraDriver::boot(DriverConfig const& Config) {
    if (IsBooted) {
        return {};   // 幂等
    }

    // ① 内存分配器 —— 必须在首次分配前配置
    AllocatorFacade::configure(AllocatorConfig{});
    // TODO: 从 DriverConfig 解析分配器参数(分片数 / 页保留 / 观测器绑定).

    // ② 日志系统 —— 必须先于一切输出; 启动失败则引导失败(无处报告错误)
    runtime::Logger::Config LogConfig = runtime::Logger::DefaultConfig;
    LogConfig.FilePath = "pictor.log";
    LogConfig.MinimumLevel = runtime::levels::Trace;
    if (!runtime::Logger::self().start(LogConfig)) {
        std::fprintf(stderr, "[pictor] 日志系统启动失败\n");
        return std::unexpected(makeScopeFailedError("日志系统启动失败"));
    }
    LoggerStarted = true;

    // ②.5 watchdog —— 日志就绪后立即拉起(引擎/游戏初始化期间崩溃同样被监控).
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

    // ③ 任务线程池(之后 Task / TaskScope / Graph 才可用)
    TaskPool = std::make_unique<WorkerPool>(WorkerPoolConfig{
        .WorkerCount              = Config.WorkerCount,   // 0 = 硬件并发
        .EnablePrewarmThreadCache = true,
        .SpinCount                = 64,
    });

    // ④ 平台: 后端 + 窗口 + 事件源
    if (auto Result = bootPlatform(Config); !Result) {
        shutdown();   // 回滚已就绪部分(幂等)
        return Result;
    }

    // ⑤ 渲染器: RHI 后端/设备/交换链/帧槽位 + RhiThread
    if (auto Result = bootRhi(); !Result) {
        shutdown();
        return Result;
    }

    IsBooted = true;
    LOG_INFO(LogDriver, "底层底座就绪(内存分配器/日志/任务线程池/窗口/RHI)");
    return {};
}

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

    LOG_INFO(LogDriver, "平台就绪(SDL3 底座, 主窗口 {}x{})",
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

FrameInputState const& InfraDriver::pollFrameInput() noexcept {
    if (Watchdog) {
        Watchdog->heartbeat();   // 游戏线程心跳(每帧): 时间戳 + epoch 回显
    }
    // 边沿清零: 每次调用只报告本帧新发生的事件
    FrameInput.LeftPressed = false;
    FrameInput.LeftReleased = false;
    FrameInput.HasResize = false;
    FrameInput.QuitRequested = false;
    if (!Application) {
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
                }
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
    return FrameInput;
}

void InfraDriver::shutdown() noexcept {
    // 逆序: RHI → 平台 → 任务池 → 日志(幂等可重入)
    if (RhiBooted) {
        if (pictor::rhi::RhiSystem::self().isInitialized()) {
            pictor::rhi::RhiSystem::self().waitForAllFrames();
        }
        pictor::rhi::RhiSystem::self().shutdown();
        RhiBooted = false;
    }
    if (Application) {
        Application->shutdown();
        Application.reset();
    }
    MainWindow = InvalidWindow;
    if (TaskPool) {
        TaskPool->requestStop();
        TaskPool.reset();
    }
    if (LoggerStarted) {
        LOG_INFO(LogDriver, "底层底座已关闭");
        if (Watchdog) {
            if (WatchdogSinkId != 0) {
                runtime::Logger::self().flush();               // 末批日志仍转发给 watchdog
                (void)runtime::Logger::self().unregisterSink(WatchdogSinkId);
                WatchdogSinkId = 0;
            }
            Watchdog->stop();   // GracefulStop 握手(≤500ms), watchdog 收尾退出
            Watchdog = nullptr;
        }
        runtime::Logger::self().stop();
        LoggerStarted = false;
    }
    IsBooted = false;
}

} // namespace infra
