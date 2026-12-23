#pragma once
// ============================================================================
// InfraDriver.hpp — 引擎无关的底层启动框架(所有游戏共用的最薄公共底座)
// ============================================================================
//
// 职责: 按序启动底层服务 —— 内存分配器 → 日志 → 任务线程池 → 平台(窗口 /
// 事件)→ RHI 渲染器; 每帧事件泵与帧输入快照; 逆序关闭(幂等可重入).
//
// 边界: 不包含引擎语义(模块体系 / 子系统图 / 游戏流程), 不依赖 engine /
// mirfak / caelum —— 渲染框架与 UI 由根模块(引擎或游戏)在 boot 之后自行
// 拉起。本类被根模块内嵌编译(路径 A: engine.dll; 路径 B: game.dll),
// 是基础静态核心的进程内唯一所有者.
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

/**
 * @brief 底层底座启动配置(窗口 / 任务池; 与引擎层选项无关).
 */
struct DriverConfig {
    std::string Title{"Pictor"};
    int32_t     WindowWidth{1280};
    int32_t     WindowHeight{720};
    size_t      WorkerCount{0};   // 0 = 硬件并发数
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
    bool     QuitRequested{false};  // 窗口关闭 / 系统退出请求
    bool     HasResize{false};      // 窗口像素尺寸变化(待交换链重建)
    uint32_t ResizeWidth{0};
    uint32_t ResizeHeight{0};
};

/**
 * @brief 底层启动框架: 底座就绪 → 根模块(引擎/游戏)接手 → 逆序关闭.
 * @note 线程契约: boot / pollFrameInput / shutdown 均在主线程调用.
 */
class InfraDriver {
public:
    InfraDriver() = default;
    ~InfraDriver();

    InfraDriver(InfraDriver const&) = delete;
    InfraDriver& operator=(InfraDriver const&) = delete;

    /**
     * @brief 逐阶段启动底层服务(内存 → 日志 → 任务池 → 窗口 → RHI).
     * @param Config 启动配置
     * @return 成功为空; 任一阶段失败时已就绪部分逆序回滚并带出错误
     */
    std::expected<void, TaskError> boot(DriverConfig const& Config);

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
     * @brief 底座是否已完整就绪.
     */
    [[nodiscard]] bool isBooted() const noexcept { return IsBooted; }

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
     * @brief 主窗口句柄(boot 后有效).
     */
    [[nodiscard]] WindowRef getMainWindow() const noexcept { return MainWindow; }

    /**
     * @brief 逆序关闭: RHI → 平台 → 任务池 → 日志(幂等可重入).
     */
    void shutdown() noexcept;

private:
    std::expected<void, TaskError> bootPlatform(DriverConfig const& Config);
    std::expected<void, TaskError> bootRhi();

    // —— 成员(无尾下划线; 启动顺序即声明顺序, 关闭取逆序) ——
    std::unique_ptr<WorkerPool>         TaskPool;
    std::unique_ptr<GenericApplication> Application;
    WindowRef                           MainWindow{InvalidWindow};
    FrameInputState                     FrameInput;
    std::span<PlatformEvent const>      FrameEvents;   // 本帧事件视图(poll 后有效)
    bool                                RhiBooted{false};
    bool                                LoggerStarted{false};
    bool                                IsBooted{false};

    // watchdog(②.5 启动: 日志就绪后立即拉起; 每帧心跳; 关闭时优雅握手).
    // 指向单例 WatchdogClient::self() —— 游戏侧检查点/策略 API 走同一实例.
    pictor::watchdog::WatchdogClient* Watchdog{nullptr};
    uint64_t                           WatchdogSinkId{0};   // 日志转发 sink 句柄(0 = 未注册)
};

} // namespace infra
