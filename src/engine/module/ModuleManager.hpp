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
// 模块来源分两种: registerModule(引擎内置, 进程内构造)与
// loadModuleFromLibrary(动态库: dlopen/LoadLibrary + C 链接工厂
// PictorCreateSubModule/PictorDestroySubModule + apiVersion 握手; 同工具链
// C++ ABI, 见 ISubModule.hpp). 动态库句柄存续到全部模块销毁之后
// (声明顺序保证: Handles 先于 Modules 析构).

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <infra/task/TaskError.hpp>

#include <engine/module/ISubModule.hpp>

namespace infra {
class ModuleHandle;
}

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
     * @brief 注册内置模块(引擎进程内构造)
     * @param Module 模块实例, 所有权转移给管理器
     * @note 注册顺序即 tick 顺序与关闭逆序; 模块级硬依赖必须在注册时点
     *       之前出现(TODO: 插件目录的拓扑加载)
     */
    void registerModule(std::unique_ptr<ISubModule> Module);

    /**
     * @brief 从动态库加载模块并注册(顺序同 registerModule)
     * @param Path 动态库路径
     * @param Optional 可选模块: 加载失败只告警不报错(降级启动)
     * @return 加载/握手失败时错误带出(Optional 时静默降级)
     */
    std::expected<void, infra::TaskError>
    loadModuleFromLibrary(std::filesystem::path const& Path, bool Optional);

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
    // 动态库句柄先于模块实例析构(成员逆序销毁): 卸载时工厂析构已完成
    std::vector<infra::ModuleHandle> DynamicHandles;
    std::vector<std::unique_ptr<ISubModule, DestroySubModuleFn>> Modules;
    std::vector<ESubModuleState> States;
    std::optional<std::chrono::steady_clock::time_point> LastTick;   // dt 计算
    bool IsInitialized = false;
};

} // namespace pictor
