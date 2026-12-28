#pragma once
// ============================================================================
// InfraDriver.hpp — 引擎无关的底层启动框架(所有游戏共用的最薄公共底座)
// ============================================================================
//
// 职责: 按序启动底层服务, 每个系统都是独立、幂等的"初始化 / 就绪查询 /
// 关闭"三件套 ——
//   ① 内存分配器  ② 日志系统  ②.5 watchdog  ③ 任务线程池
//   ④ 底层 UI(平台窗口 / 事件)  ⑤ RHI 渲染器
// 另负责每帧事件泵与帧输入快照; 关闭取逆序.
//
// 两种使用层次:
//   * 全流程(默认入口链 / 未劫持 main):
//       boot() 按固定顺序启动全部底层系统, 任一阶段失败即逆序回滚;
//       shutdown() 逆序关闭(幂等可重入). 根模块入口经此使用 ——
//       EngineEntry.cpp(引擎路径)与 RootEntry.cpp(无引擎路径).
//   * 分阶段(开发者劫持 main, 按需组合):
//       initializeMemory / initializeLogger / startWatchdog /
//       initializeTaskPool / initializePlatform / initializeRhi 各自独立
//       调用(幂等, 后置阶段自动校验前置依赖), 用 is*Ready 系列查询就绪,
//       以 shutdownRhi / shutdownPlatform / shutdownTaskPool / stopWatchdog /
//       shutdownLogger 逆序关闭 —— 例如无窗口工具只需内存/日志/任务池.
//
// 边界: 不包含引擎语义(模块体系 / 子系统图 / 游戏流程), 不依赖 engine /
// mirfak / caelum —— 渲染框架与 UI 由根模块(引擎或游戏)在 infra 初始化
// 完成之后自行拉起。本类被根模块内嵌编译(路径 A: engine.dll; 路径 B:
// game.dll), 是基础静态核心的进程内唯一所有者.
//
// 命名遵循 docs/devnote.md: 类型/成员大驼峰(成员无尾下划线)、函数小驼峰、
// const 写在类型右侧、size_t/int32_t 不带 std::.

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/PlatformEvent.hpp>
#include <infra/platform/PlatformTypes.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace pictor::rhi {
class RhiSystem;
}

// 前置声明: watchdog 客户端(实现于 infra/launcher/watchdog, 经 InfraDriver 启动/心跳/收尾)
namespace pictor::watchdog {
class WatchdogClient;
}

namespace infra {

// 窗口默认标题等显示名由构建注入(PICTOR_APP_NAME, 见打包策略脚本);
// 未注入时回退仓库默认名(如外部以 add_subdirectory 消费且未开启打包).
#ifndef PICTOR_APP_NAME
#    define PICTOR_APP_NAME "Pictor"
#endif

/**
 * @brief 底层底座启动配置(窗口 / 任务池 / 日志; 与引擎层选项无关).
 */
struct DriverConfig {
    std::string Title{PICTOR_APP_NAME};
    int32_t     WindowWidth{1280};
    int32_t     WindowHeight{720};
    size_t      WorkerCount{0};            // 0 = 硬件并发数
    std::string LogFile{"pictor.log"};     // 日志文件路径(② 日志系统阶段使用)
};

/**
 * @brief 一帧的底层输入快照(事件泵翻译结果; 边沿在 pollFrameInput 消费).
 */
struct FrameInputState {
    float    MouseX{0};
    float    MouseY{0};
    bool     LeftPressed{false};    // 本帧按下(边沿)
    bool     LeftReleased{false};   // 本帧抬起(边沿)
    bool     LeftHeld{false};       // 按住(拖拽)
    // 评审新增 2026-12-24(相机控制): 右键边沿/按住 + 本帧累计相对位移
    // (PointerMoved 的 RelativeX/Y 逐事件累加; 帧首清零) + 按住的键位掩码
    // (跨帧持久: KeyDown 置位 / KeyUp 清除; EKey 词汇见 PlatformTypes.hpp)。
    bool     RightPressed{false};
    bool     RightReleased{false};
    bool     RightHeld{false};
    float    MouseRelX{0};
    float    MouseRelY{0};
    KeyMask  HeldKeys{};
    bool     QuitRequested{false};  // 窗口关闭 / 系统退出请求
    bool     HasResize{false};      // 窗口像素尺寸变化(待交换链重建)
    uint32_t ResizeWidth{0};
    uint32_t ResizeHeight{0};
};

/**
 * @brief 底层启动框架: 底座就绪 → 根模块(引擎/游戏)接手 → 逆序关闭.
 * @note 线程契约: 初始化 / pollFrameInput / 关闭 均在主线程调用.
 */
class InfraDriver {
public:
    InfraDriver() = default;
    ~InfraDriver();

    InfraDriver(InfraDriver const&) = delete;
    InfraDriver& operator=(InfraDriver const&) = delete;

    // ============================ 全流程 ====================================

    /**
     * @brief 逐阶段启动底层系统(内存 → 日志 → watchdog → 任务池 → 底层 UI
     *        → RHI), 任一阶段失败时已就绪部分逆序回滚并带出错误.
     * @param Config 启动配置
     * @return 成功为空; 失败带出首个失败阶段的错误
     */
    std::expected<void, TaskError> boot(DriverConfig const& Config);

    /**
     * @brief 逆序关闭: RHI → 底层 UI → 任务池 → watchdog → 日志(幂等可重入).
     */
    void shutdown() noexcept;

    // ======================= 分阶段初始化(幂等) ==============================
    // 供劫持 main 的开发者按需组合; 后置阶段校验前置依赖(例如 initializeRhi
    // 要求底层 UI 已就绪). 任一阶段失败只撤销本阶段的部分工作, 由调用方决定
    // 是否继续或逆序关闭.

    /**
     * @brief ① 初始化内存分配器(首次分配前配置; 进程生命周期内仅一次).
     */
    std::expected<void, TaskError> initializeMemory();

    /**
     * @brief ② 初始化日志系统(必须先于一切输出; 失败即引导失败).
     * @param Config 启动配置(取 LogFile)
     */
    std::expected<void, TaskError> initializeLogger(DriverConfig const& Config);

    /**
     * @brief ②.5 启动 watchdog(日志就绪后立即拉起; 失败降级不阻断启动).
     */
    std::expected<void, TaskError> startWatchdog();

    /**
     * @brief ③ 初始化任务线程池(之后 Task / TaskScope / Graph 才可用).
     * @param Config 启动配置(取 WorkerCount; 0 = 硬件并发)
     */
    std::expected<void, TaskError> initializeTaskPool(DriverConfig const& Config);

    /**
     * @brief ④ 初始化底层 UI: 平台后端 + 主窗口 + 事件源.
     * @param Config 启动配置(取 Title / WindowWidth / WindowHeight)
     */
    std::expected<void, TaskError> initializePlatform(DriverConfig const& Config);

    /**
     * @brief ⑤ 初始化 RHI 渲染器: 后端/设备/交换链/帧槽位 + RhiThread.
     * @note 依赖底层 UI(主窗口原生句柄), 先 initializePlatform.
     */
    std::expected<void, TaskError> initializeRhi();

    // ======================= 分阶段就绪查询 ==================================

    [[nodiscard]] bool isMemoryReady() const noexcept { return MemoryReady; }
    [[nodiscard]] bool isLoggerReady() const noexcept { return LoggerStarted; }
    [[nodiscard]] bool isWatchdogRunning() const noexcept { return Watchdog != nullptr; }
    [[nodiscard]] bool isTaskPoolReady() const noexcept { return TaskPool != nullptr; }
    [[nodiscard]] bool isPlatformReady() const noexcept { return Application != nullptr; }
    [[nodiscard]] bool isRhiReady() const noexcept { return RhiBooted; }

    /**
     * @brief 底座是否已完整就绪(boot 全流程完成).
     */
    [[nodiscard]] bool isBooted() const noexcept { return IsBooted; }

    // ======================= 分阶段关闭(幂等) ================================
    // 逆序调用: 后启动的先关闭.

    /**
     * @brief ⑤ 关闭 RHI(停 RhiThread / 排空在途帧 / 释放设备与交换链).
     */
    void shutdownRhi() noexcept;

    /**
     * @brief ④ 关闭底层 UI(销毁主窗口 / 停平台后端).
     */
    void shutdownPlatform() noexcept;

    /**
     * @brief ③ 关闭任务线程池(请求停止并释放).
     */
    void shutdownTaskPool() noexcept;

    /**
     * @brief ②.5 停止 watchdog(日志 sink 注销 + GracefulStop 握手).
     */
    void stopWatchdog() noexcept;

    /**
     * @brief ② 关闭日志系统.
     */
    void shutdownLogger() noexcept;

    // ============================ 帧级服务 ===================================

    /**
     * @brief 每帧调用一次: 泵平台事件并翻译为帧输入快照(边沿本调用消费).
     * @return 本帧快照(下次调用前有效)
     */
    [[nodiscard]] FrameInputState const& pollFrameInput() noexcept;

    /**
     * @brief 本帧平台事件视图(pollFrameInput 已泵取; 下次 poll 前有效).
     * @note 引擎上层(UI/输入)经此翻译键盘/文本/拖放等未进快照的事件.
     */
    [[nodiscard]] std::span<PlatformEvent const> frameEvents() const noexcept { return FrameEvents; }

    /**
     * @brief 任务线程池(引擎/游戏共享; 底座所有).
     */
    [[nodiscard]] WorkerPool& getTaskPool() noexcept { return *TaskPool; }

    /**
     * @brief 平台门面(窗口 / 事件 / 显示器; 已初始化).
     */
    [[nodiscard]] GenericApplication& getApplication() noexcept { return *Application; }

    /**
     * @brief RHI 渲染系统单例(设备 / 交换链 / 帧槽位; 已初始化).
     */
    [[nodiscard]] pictor::rhi::RhiSystem& getRhi() noexcept;

    /**
     * @brief 主窗口句柄(底层 UI 就绪后有效).
     */
    [[nodiscard]] WindowRef getMainWindow() const noexcept { return MainWindow; }

private:
    std::expected<void, TaskError> bootPlatform(DriverConfig const& Config);
    std::expected<void, TaskError> bootRhi();

    /// @brief 总线唯一释放点(帧末): flushAll 经异常防护包裹(订阅者回调
    ///        异常吞掉并记录, 剩余延迟事件下一帧继续派发).
    void flushEventBuses() noexcept;

    // —— 成员(无尾下划线; 启动顺序即声明顺序, 关闭取逆序) ——
    bool                                MemoryReady{false};   // ① 分配器已配置(进程级一次)
    bool                                LoggerStarted{false}; // ② 日志已启动
    bool                                WatchdogStarted{false}; // ②.5 watchdog 已尝试启动(成败只试一次)
    std::unique_ptr<WorkerPool>         TaskPool;             // ③ 任务线程池
    std::unique_ptr<GenericApplication> Application;          // ④ 底层 UI(平台)
    WindowRef                           MainWindow{InvalidWindow};
    FrameInputState                     FrameInput;
    std::span<PlatformEvent const>      FrameEvents;   // 本帧事件视图(poll 后有效)
    bool                                RhiBooted{false};     // ⑤ RHI 已初始化
    bool                                IsBooted{false};

    // watchdog(②.5 启动: 日志就绪后立即拉起; 每帧心跳; 关闭时优雅握手).
    // 指向单例 WatchdogClient::self() —— 游戏侧检查点/策略 API 走同一实例.
    pictor::watchdog::WatchdogClient* Watchdog{nullptr};
    uint64_t                           WatchdogSinkId{0};   // 日志转发 sink 句柄(0 = 未注册)
};

} // namespace infra
