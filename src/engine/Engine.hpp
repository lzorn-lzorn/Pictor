#pragma once
// ============================================================================
// Engine.hpp — 引擎外壳(单例)与启动配置
// ============================================================================
//
// Engine 负责组合 Initializer(引导 + 子系统图)与 ModuleManager(子模块生命
// 周期), 并暴露 启动 / 帧 / 关闭 三个入口:
//   * initialize: PreInitialize 引导底层系统 → 注册内置模块(renderer/ui/game)
//     → 经 ModuleManager 驱动 ISubModule 生命周期节点 ②~⑤;
//   * tick/loop: 主循环经 ModuleManager 逐模块 tick(帧级信号走值通道);
//   * shutdown: 模块级逆序关闭 → 子系统逆拓扑关闭 → 池/日志收尾(幂等).

#include <cstddef>
#include <expected>
#include <memory>
#include <string>

#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace pictor {

class Initializer;
class ModuleManager;

// 引擎启动配置(命令行 / ini 解析结果)
struct EngineConfig final {
    std::string Title = "Pictor";
    int         WindowWidth = 1280;
    int         WindowHeight = 720;
    size_t      WorkerCount = 0;   // 0 = 硬件并发数
    // TODO: 日志级别 / 资源根目录 / 音频设备 / 渲染校验层开关 ...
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

    // 完整启动: PreInitialize(引导) → 内置模块注册 → 模块生命周期 ②~⑤
    std::expected<void, infra::TaskError> initialize(EngineConfig const& Config);

    // 主循环单帧: 经模块管理器逐模块 tick; 继续运行返回空值; 停止/失败经
    // 值通道携带原因(QuitRequested = 正常停止). 冷路径异常向上抛出, 由
    // loop() 捕获.
    std::expected<void, infra::TaskError> tick();

    // 事件循环: 反复 tick() 直至停止/失败; 正常停止返回退出码 0,
    // 失败返回错误(值通道); 冷路径异常经 try-catch 转为错误带出,
    // 因此本函数 noexcept.
    std::expected<int, infra::TaskError> loop() noexcept;

    // 关闭: 模块级逆序(⑦⑧)→ 子系统逆拓扑 → 池/日志收尾(幂等)
    void shutdown() noexcept;

    [[nodiscard]] infra::WorkerPool& getTaskPool() noexcept;

private:
    Engine() = default;
    ~Engine();

    std::unique_ptr<Initializer> InitializerPtr;
    std::unique_ptr<ModuleManager> ModuleManagerPtr;
};

} // namespace pictor
