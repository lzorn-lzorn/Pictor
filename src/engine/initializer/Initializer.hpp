#pragma once
// ============================================================================
// Initializer.hpp — 引擎初始化器(引导 + 子系统依赖图)
// ============================================================================
//
// 模块化重构后的定位: Initializer 语义上只是"初始化器" ——
//   * PreInitialize:   引导阶段 —— 任务系统可用之前的最小初始化
//     (底层系统: 内存分配器 / LOG 系统 / 任务线程池);
//   * getRegistry:     子系统注册表 —— 各模块(经 ModuleManager)在
//     registerSubsystems 期间把子系统上交(所有权转移);
//   * runSubsystems:   统一依赖图 —— 全部模块注册完成后构建跨模块图并
//     并行执行(尊重阶段/依赖/亲和/优先级);
//   * shutdownSubsystems: 逆拓扑关闭子系统(幂等, 只关确已 Done 的节点);
//   * shutdown:        收尾 —— 池停止 + LOG 落盘(幂等).
//
// 帧循环(tick)与模块生命周期(⑦⑧)不再属于本类: 前者由 ModuleManager 经
// ISubModule::tick 驱动, 后者由 ModuleManager::shutdown 编排、本类只提供
// 子系统级的逆拓扑关闭原语.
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
#include <engine/module/ISubModule.hpp>

namespace pictor {

class Initializer {
public:
    Initializer();
    ~Initializer();

    Initializer(Initializer const&) = delete;
    Initializer& operator=(Initializer const&) = delete;

    // 阶段 A: 引导(任务系统可用之前); 返回 false 表示引导失败
    bool PreInitialize(EngineConfig const& InConfig);

    /**
     * @brief 子系统注册表(模块经它上交子系统, 所有权转移)
     */
    [[nodiscard]] ISubsystemRegistry& getRegistry() noexcept { return *Registry; }

    // 阶段 C: 全部模块完成 registerSubsystems/onInitialize 后, 构建统一
    // 依赖图并执行; 失败时回滚已 Done 的子系统
    std::expected<void, infra::TaskError> runSubsystems();

    // 阶段 E(子系统级): 逆拓扑关闭(幂等; 只关确已 Done 的节点)
    void shutdownSubsystems() noexcept;

    // 收尾: 子系统逆拓扑关闭 + 线程池停止 + LOG 落盘(幂等)
    void shutdown() noexcept;

    [[nodiscard]] infra::WorkerPool& getTaskPool() noexcept { return *TaskPool; }
    [[nodiscard]] EngineContext& context() noexcept { return Context; }

private:
    std::expected<void, infra::TaskError> buildAndRun(std::chrono::milliseconds Timeout);

    // —— 成员(无后置下划线) ——
    std::unique_ptr<infra::WorkerPool> TaskPool;
    infra::GraphBuilder InitBuilder;
    std::unique_ptr<ISubsystemRegistry> Registry;        // 实现位于 .cpp(含子系统所有权)
    std::unordered_map<std::string, infra::NodeId> NodeByName;
    std::unordered_map<uint32_t, IEngineSubsystem*> SubsystemByIndex;
    std::vector<infra::NodeId> ShutdownOrder;            // 逆拓扑(后初始化先关)
    infra::GraphDef InitGraph;
    std::optional<infra::GraphRun> Run;
    EngineContext Context;
    EngineConfig Config;
    bool IsInitialized = false;
};

} // namespace pictor
