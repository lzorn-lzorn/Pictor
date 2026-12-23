#pragma once
// ============================================================================
// Engine.hpp — 引擎外壳(单例)与启动配置
// ============================================================================
//
// Engine 负责组合 Initializer(子系统图)与 ModuleManager(子模块生命周期),
// 并暴露 启动 / 帧 / 关闭 三个入口:
//   * initialize: 接入底座(InfraDriver 已完成 infra 初始化)→ 调用引擎
//     初始化器(Initializer): 注册内置模块(renderer/ui)→ 按配置动态加载
//     游戏模块 → 经 ModuleManager 驱动 ISubModule 生命周期节点 ②~⑤
//     (即"执行引擎初始化器, 启动引擎系统"); 初始化完成末段由
//     GameplaySubsystem(Stage::Gameplay)拉起 Game;
//   * tick/loop: 主循环经 ModuleManager 逐模块 tick(帧级信号走值通道);
//   * shutdown: 模块级逆序关闭 → 子系统逆拓扑关闭(幂等).
//
// 底层底座(内存/日志/watchdog/任务池/底层UI/RHI)由 infra::InfraDriver 在
// 引擎之前完成 infra 初始化, 引擎经引用消费 —— 引擎层只负责"对游戏的理解"
// (模块体系/子系统图/渲染/UI).

#include <cstddef>
#include <expected>
#include <memory>
#include <string>

#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace infra {
class InfraDriver;
}

namespace pictor {

class Initializer;
class ModuleManager;

// 游戏模块真实文件名由 CMake 注入(Windows: game.dll; macOS/Linux: libGame.so);
// 未被注入时(独立包含编译)保留旧默认, 与原先行为一致.
#ifndef PICTOR_GAME_MODULE_NAME
#  define PICTOR_GAME_MODULE_NAME "game.dll"
#endif

// 引擎启动配置(引擎层选项; 窗口/任务池等底层选项在 infra::DriverConfig)
struct EngineConfig final {
    std::string GameModule = PICTOR_GAME_MODULE_NAME;   // 引擎运行时加载的游戏模块路径
    // TODO: 模块清单路径 / 日志级别透传 ...
};

// 引擎运行期共享上下文(注入到各子系统)
struct EngineContext {
    infra::WorkerPool* TaskPool = nullptr;
    // TODO: 文件系统 / 资产流 / 事件总线 / 日志 等共享服务指针
};

// 引擎外壳
class Engine {
public:
    static Engine& self() noexcept;

    Engine(Engine const&) = delete;
    Engine& operator=(Engine const&) = delete;

    // 完整启动: infra 初始化(InfraDriver)之后的引擎阶段 —— 调用引擎初始化器
    // (Initializer)启动引擎系统; 初始化完成末段拉起 Game 模块(game.dll)
    std::expected<void, infra::TaskError> initialize(EngineConfig const& Config,
                                                     infra::InfraDriver& Driver);

    // 主循环单帧: 经模块管理器逐模块 tick; 继续运行返回空值; 停止/失败经
    // 值通道携带原因(QuitRequested = 正常停止). 冷路径异常向上抛出, 由
    // loop() 捕获.
    std::expected<void, infra::TaskError> tick();

    // 事件循环: 反复 tick() 直至停止/失败; 正常停止返回退出码 0,
    // 失败返回错误(值通道); 冷路径异常经 try-catch 转为错误带出,
    // 因此本函数 noexcept.
    std::expected<int, infra::TaskError> loop() noexcept;

    // 关闭: 模块级逆序(⑦⑧)→ 子系统逆拓扑(幂等); 底座归 InfraDriver 关闭
    void shutdown() noexcept;

    // 底座任务池(InfraDriver 所有, 引擎经此共享)
    [[nodiscard]] infra::WorkerPool& getTaskPool() noexcept;

private:
    Engine() = default;
    ~Engine();

    std::unique_ptr<Initializer> InitializerPtr;
    std::unique_ptr<ModuleManager> ModuleManagerPtr;
    infra::InfraDriver* DriverPtr = nullptr;   // 底层底座(窗口/RHI/任务池)
};

} // namespace pictor
