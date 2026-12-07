#pragma once
// ============================================================================
// Initializer.hpp — 引擎初始化编排器
// ============================================================================
//
// 两层启动模型:
//   * PreInitialize: 引导阶段 —— 任务系统可用之前的最小初始化(内存/日志/线程池);
//   * Initialize:    子系统注册 → 依赖图构建 → 并行执行(尊重依赖/亲和/优先级).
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

#include <runtime/engine/Engine.hpp>
#include <runtime/engine/EngineSubsystem.hpp>

namespace pictor::render { class Renderer; }

namespace pictor::runtime {

class Initializer {
public:
    Initializer();
    ~Initializer();

    Initializer(Initializer const&) = delete;
    Initializer& operator=(Initializer const&) = delete;

    // 阶段 A: 引导(任务系统可用之前); 返回 false 表示引导失败
    bool PreInitialize(EngineConfig const& InConfig);

    // 阶段 B + C: 注册子系统 + 图驱动初始化
    std::expected<void, infra::TaskError> Initialize();

    // 阶段 D: 主循环单帧; 返回 false 表示请求退出
    bool Tick();

    // 阶段 E: 逆拓扑关闭(幂等)
    void Shutdown() noexcept;

    [[nodiscard]] infra::WorkerPool& taskPool() noexcept { return *TaskPool; }
    [[nodiscard]] EngineContext& context() noexcept { return Context; }

private:
    void RegisterSubsystems();
    std::expected<void, infra::TaskError> BuildAndRun(std::chrono::milliseconds Timeout);
    void ShutdownInitialized() noexcept;

    // —— 成员(无后置下划线) ——
    std::unique_ptr<infra::WorkerPool> TaskPool;
    infra::GraphBuilder InitBuilder;
    std::vector<std::unique_ptr<IEngineSubsystem>> Subsystems;
    std::unordered_map<std::string, infra::NodeId> NodeByName;
    std::unordered_map<uint32_t, IEngineSubsystem*> SubsystemByIndex;
    std::vector<infra::NodeId> ShutdownOrder;      // 逆拓扑(后初始化先关)
    infra::GraphDef InitGraph;
    std::optional<infra::GraphRun> Run;
    render::Renderer* RendererPtr = nullptr;       // 主循环驱动渲染
    EngineContext Context;
    EngineConfig Config;
    bool IsInitialized = false;
};

} // namespace pictor::runtime
