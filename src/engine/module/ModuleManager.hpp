#pragma once
// ============================================================================
// ModuleManager.hpp — 子模块生命周期管理器
// ============================================================================
//
// 引擎装载子模块(renderer / ui / game)并经 ISubModule 的生命周期节点统一驱动:
//   initialize(): ② 模块级依赖声明与校验 → ③ 子系统注册(所有权转移)
//                 → ④ onInitialize(模块级)→ [Initializer] 子系统图并行执行
//                 → ⑤ onPostInitialize(跨模块接线);
//   tick():       ⑥ 按注册序逐模块 tick(dt); 首个值通道错误(如 QuitRequested)
//                 带出, 引擎据此停止主循环;
//   shutdown():   ⑦ onPreShutdown(模块级逆序)→ [Initializer] 子系统逆拓扑关闭
//                 → ⑧ onShutdown(模块级逆序), 幂等可重入.
//
// 失败语义: initialize() 任一节点失败 → 内部回滚(复用 shutdown() 路径,
// 按状态只回滚已过 ④ 的模块)+ 原错误带出. 回滚/关闭幂等: 同一模块的
// ⑦⑧ 只执行一次(状态机保证).

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <infra/task/TaskError.hpp>

#include <engine/module/ISubModule.hpp>

namespace pictor {

class Initializer;

// 子模块生命周期管理器
class ModuleManager {
public:
    explicit ModuleManager(Initializer& InInitializer);
    ~ModuleManager();

    ModuleManager(ModuleManager const&) = delete;
    ModuleManager& operator=(ModuleManager const&) = delete;

    /**
     * @brief 注册静态模块(引擎内置: renderer / ui / game)
     * @param Module 模块实例, 所有权转移给管理器
     * @note 注册顺序即 tick 顺序与关闭逆序; 模块级硬依赖必须在注册时点
     *       之前出现(TODO: 插件目录的拓扑加载)
     */
    void registerModule(std::unique_ptr<ISubModule> Module);

    /**
     * @brief ②~⑤ 生命周期初始化(失败时内部回滚并原样带出错误)
     */
    std::expected<void, infra::TaskError> initialize();

    /**
     * @brief ⑥ 主循环单帧: 逐模块 tick(dt); 首个值通道错误带出
     * @return QuitRequested = 正常退出; 其余为故障
     */
    std::expected<void, infra::TaskError> tick();

    /**
     * @brief ⑦⑧ 关闭(幂等; 可重入, 亦用于初始化失败的回滚)
     */
    void shutdown() noexcept;

private:
    [[nodiscard]] bool hasModule(std::string_view Name) const noexcept;

    Initializer& Init;
    std::vector<std::unique_ptr<ISubModule>> Modules;
    std::vector<ESubModuleState> States;
    std::optional<std::chrono::steady_clock::time_point> LastTick;   // dt 计算
    bool IsInitialized = false;
};

} // namespace pictor
