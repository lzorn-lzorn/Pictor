#pragma once
// ============================================================================
// Initializer.hpp — 引擎初始化编排器
// ============================================================================
//
// 两层启动模型:
//   * PreInitialize: 引导阶段 —— 任务系统可用之前的最小初始化
//     (底层系统: 内存分配器 / LOG 系统 / 任务线程池);
//   * initialize:    子系统注册 → 依赖图构建 → 并行执行(尊重依赖/亲和/优先级):
//     renderer(窗口 + RHI 系统/RhiThread)→ gameplay(Game 资源与帧逻辑).
//
// 约定: 成员命名无后置下划线.

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <infra/task/TaskError.hpp>
#include <infra/task/TaskGraph.hpp>
#include <infra/task/WorkerPool.hpp>

#include <engine/Engine.hpp>
#include <engine/initializer/EngineSubsystem.hpp>

namespace pictor::render { class Renderer; }

namespace pictor {

class Game;

class Initializer {
public:
    Initializer();
    ~Initializer();

    Initializer(Initializer const&) = delete;
    Initializer& operator=(Initializer const&) = delete;

    // 阶段 A: 引导(任务系统可用之前); 返回 false 表示引导失败
    bool PreInitialize(EngineConfig const& InConfig);

    // 阶段 B + C: 注册子系统 + 图驱动初始化
    std::expected<void, infra::TaskError> initialize();

    // 阶段 D: 主循环单帧; 继续运行返回空值, 停止返回 QuitRequested /
    //         失败原因错误; 冷路径异常(不应发生的故障)向上抛出, 由 Engine::loop 捕获
    std::expected<void, infra::TaskError> tick();

    // 阶段 E: 逆拓扑关闭(幂等)
    void shutdown() noexcept;

    [[nodiscard]] infra::WorkerPool& getTaskPool() noexcept { return *TaskPool; }
    [[nodiscard]] EngineContext& context() noexcept { return Context; }

private:
    void registerSubsystems();
    std::expected<void, infra::TaskError> buildAndRun(std::chrono::milliseconds Timeout);
    void shutdownInitialized() noexcept;

    // —— 成员(无后置下划线) ——
    std::unique_ptr<infra::WorkerPool> TaskPool;
    infra::GraphBuilder InitBuilder;
    std::vector<std::unique_ptr<IEngineSubsystem>> Subsystems;
    std::unordered_map<std::string, infra::NodeId> NodeByName;
    std::unordered_map<uint32_t, IEngineSubsystem*> SubsystemByIndex;
    std::vector<infra::NodeId> ShutdownOrder;      // 逆拓扑(后初始化先关)
    infra::GraphDef InitGraph;
    std::optional<infra::GraphRun> Run;
    render::Renderer* RendererPtr = nullptr;       // 事件轮询 / 交换链重建
    Game* GamePtr = nullptr;                       // 主循环驱动游戏逻辑与渲染
    std::optional<std::chrono::steady_clock::time_point> LastTick;   // dt 计算
    EngineContext Context;
    EngineConfig Config;
    bool IsInitialized = false;
};

} // namespace pictor
