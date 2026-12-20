#pragma once
// ============================================================================
// Initializer.hpp — 引擎初始化器(子系统依赖图)
// ============================================================================
//
// 重构后的定位: Initializer 语义上只是"初始化器" ——
//   * bootstrap:       接入底座 —— 底层系统(内存/日志/任务池/窗口/RHI)已由
//     infra::InfraDriver 启动, 本类只取任务池并建立子系统注册表;
//   * getRegistry:     子系统注册表 —— 各模块(经 ModuleManager)在
//     registerSubsystems 期间把子系统上交(所有权转移);
//   * runSubsystems:   统一依赖图 —— 全部模块注册完成后构建跨模块图并
//     并行执行(尊重阶段/依赖/亲和/优先级);
//   * shutdownSubsystems: 逆拓扑关闭子系统(幂等, 只关确已 Done 的节点);
//   * shutdown:        收尾 —— 子系统逆拓扑关闭(幂等; 任务池/日志归
//     InfraDriver 所有, 不在此关闭).
//
// 帧循环(tick)与模块生命周期(⑦⑧)不属于本类: 前者由 ModuleManager 经
// ISubModule::tick 驱动, 后者由 ModuleManager::shutdown 编排、本类只提供
// 子系统级的逆拓扑关闭原语.
//
// 约定: 成员命名无后置下划线(devnote.md).

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <infra/launcher/driver/InfraDriver.hpp>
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

    // 阶段 A: 接入底座(任务池/配置), 底层系统由 InfraDriver 提供
    void bootstrap(EngineConfig const& InConfig, infra::InfraDriver& Driver);

    /**
     * @brief 子系统注册表(模块经它上交子系统, 所有权转移)
     */
    [[nodiscard]] ISubsystemRegistry& getRegistry() noexcept { return *Registry; }

    // 阶段 C: 全部模块完成 registerSubsystems/onInitialize 后, 构建统一
    // 依赖图并执行; 失败时回滚已 Done 的子系统
    std::expected<void, infra::TaskError> runSubsystems();

    // 阶段 E(子系统级): 逆拓扑关闭(幂等; 只关确已 Done 的节点)
    void shutdownSubsystems() noexcept;

    // 收尾: 子系统逆拓扑关闭(幂等; 任务池/日志归底座)
    void shutdown() noexcept;

    [[nodiscard]] EngineContext& context() noexcept { return Context; }

private:
    std::expected<void, infra::TaskError> buildAndRun(std::chrono::milliseconds Timeout);

    // —— 成员(无后置下划线) ——
    infra::InfraDriver* Driver = nullptr;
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
    bool ShutdownDone = false;   // shutdown() 幂等去重(引擎显式关闭 + 析构兜底会各触发一次)
};

} // namespace pictor
