#pragma once
// ============================================================================
// ISubModule.hpp — 子模块生命周期接口(引擎模块系统的核心契约)
// ============================================================================
//
// 背景: 引擎的可组合单元分两级 ——
//   * SubModule(本接口): DLL 级模块边界, 一个动态库导出且仅导出一个实例
//     (例如 game.dll)。引擎经本接口的生命周期节点管理模块的
//     加载 / 初始化 / 帧循环 / 关闭 / 卸载;
//   * IEngineSubsystem: 模块内部的功能单元(渲染 / UI / 资源 / 物理 …), 由引擎
//     依赖图按阶段 / 依赖 / 亲和并行调度(见 engine/initializer/EngineSubsystem.hpp)。
//
// 生命周期节点(引擎按序驱动; 所有模块完成同一节点后才进入下一节点):
//
//   LoadModule ── dlopen/LoadLibrary + 工厂 createSubModule()
//      │
//      ├─ 1. 版本握手   module.apiVersion() == PictorSubModuleApiVersion
//      ├─ 2. 依赖声明   declareDependencies(ModuleDependencyBuilder&)
//      ├─ 3. 子系统注册 registerSubsystems(ISubsystemRegistry&) —— 所有权转移
//      ├─ 4. onInitialize()     模块级初始化(先于其子系统进入图执行)
//      │
//   [引擎] 构建跨模块统一依赖图 → 子系统 onInitialize 并行执行(复用 Initializer)
//      │
//      ├─ 5. onPostInitialize() 全部子系统 FullyReady 后的全局就绪点(跨模块接线)
//      ├─ 6. tick(dt)           主循环每帧(引擎保证主线程独占调用)
//      │
//   Shutdown 阶段(模块级逆序):
//      ├─ 7. onPreShutdown()    全局关闭前广播(停止产生新工作 / 排空在途任务)
//      ├─ [引擎] 子系统图逆拓扑 onShutdown(跨模块交错: gameplay 先于 renderer)
//      ├─ 8. onShutdown()       模块级释放(幂等, noexcept)
//      └─ UnloadModule ── destroySubModule() + 卸载动态库
//
// 失败语义: 1~5 业务失败走 std::expected<TaskError> 值通道, 引擎按已就绪
// 的逆序回滚; 6 经同一值通道带出帧级信号 —— QuitRequested 表示正常退出
// (Engine::loop 将其转为退出码 0), 其余为故障; 7.8. 为 noexcept —— 关闭路径
// 不允许失败, 释放逻辑必须幂等(回滚可能重复调用).
//
// ABI 约定(跨 DLL 边界):
//   * 工厂 / 析构函数以 C 链接导出(无符号修饰), 动态库内其它符号按需隐藏;
//   * 引擎与模块必须一致: CRT 运行库(/MD vs /MT)、C++ 标准库模式、异常与
//     迭代器调试设定、结构体对齐(/Zp)。组合不一致时加载后行为未定义;
//   * 接口演化经 PictorSubModuleApiVersion 握手: 破坏性变更必须递增版本,
//     引擎加载时校验, 不匹配即拒绝加载(显式豁免除外).
//
// 约定(devnote.md): 类型大驼峰(I- 接口, E- 枚举), 函数小驼峰动词开头,
// 成员无后置下划线, const 写类型右侧, 定宽整数(int32_t/uint32_t).
//
// 扩展点(TODO): fixedTick 定步长节点 / 模块热重载(加载→卸载→重加载) /
// 模块级依赖环检测并入图构建错误通道.

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <vector>

#include <infra/task/TaskError.hpp>
#include <engine/initializer/EngineSubsystem.hpp>

namespace pictor {

// 引擎与模块各编译一份; 破坏性变更必须递增, 不匹配时引擎拒绝加载.
inline constexpr uint32_t PictorSubModuleApiVersion = 1;

// C 链接工厂符号名(模块必须导出; 见 PICTOR_IMPLEMENT_SUBMODULE).
inline constexpr std::string_view PictorCreateSubModuleSymbol  = "PictorCreateSubModule";
inline constexpr std::string_view PictorDestroySubModuleSymbol = "PictorDestroySubModule";

// 模块自身版本(语义化; 供日志与资产/存档兼容性判断).
struct SubModuleVersion final {
    uint32_t Major{0};
    uint32_t Minor{0};
    uint32_t Patch{0};
};

// 生命周期状态(共享词汇; 状态机由引擎的模块管理器维护).
enum class ESubModuleState : uint8_t {
    Loaded          = 0,  // 对象已构造, 尚未进入生命周期(版本握手前)
    Registered      = 1,  // 依赖已声明, 子系统已注册
    Initialized     = 2,  // onInitialize 完成(其子系统可能仍在图中执行)
    PostInitialized = 3,  // onPostInitialize 完成 —— 全局就绪
    PreShutdown     = 4,  // onPreShutdown 已调用(子系统关闭前)
    Shutdown        = 5,  // onShutdown 完成, 等待卸载
    Failed          = 6,  // 某节点失败, 引擎正在回滚/卸载
};

// 模块级依赖声明构建器(declareDependencies 期间使用). 与子系统的
// DependencyBuilder 的差别: 本层以"模块"为粒度决定加载顺序与级联失败.
class ModuleDependencyBuilder {
public:
    ModuleDependencyBuilder() = default;

    // 硬依赖: 对方必须存在且已就绪, 否则本模块不加载(或加载后级联失败)
    ModuleDependencyBuilder& requireModule(std::string_view Name) {
        HardDeps.push_back(Name);
        return *this;
    }
    // 软依赖: 对方缺失时本模块降级运行(能力裁剪), 不视为失败
    ModuleDependencyBuilder& requireModuleOptionally(std::string_view Name) {
        SoftDeps.push_back(Name);
        return *this;
    }

private:
    friend class ModuleManager;   // 引擎侧模块管理器(加载顺序 / 级联校验)
    std::vector<std::string_view> HardDeps;
    std::vector<std::string_view> SoftDeps;
};

// 子系统注册表: 模块在 registerSubsystems 期间把自有子系统交给引擎
// (所有权转移; 之后由引擎统一声明依赖 / 构图 / 驱动生命周期).
class ISubsystemRegistry {
public:
    virtual ~ISubsystemRegistry() = default;

    /**
     * @brief 注册子系统, 所有权转移给引擎
     * @param Subsystem 模块创建的子系统实例; 注册后引擎负责析构
     * @note 重名由引擎在构图期检测并报 GraphBuild 错误
     */
    virtual void add(std::unique_ptr<IEngineSubsystem> Subsystem) = 0;

    /**
     * @brief 按名查找已注册子系统(跨模块; 供 onPostInitialize 接线)
     * @param Name 子系统名(注册时由 IEngineSubsystem::name() 提供)
     * @return 未找到返回 nullptr
     */
    [[nodiscard]] virtual IEngineSubsystem* find(std::string_view Name) noexcept = 0;
};

// 子模块生命周期接口 —— 一个动态库(DLL)导出且仅导出一个实现实例.
class ISubModule {
public:
    virtual ~ISubModule() = default;

    // —— 标识(引擎加载时读取; 必须稳定, 用于注册 / 日志 / 依赖校验) ——

    /**
     * @brief 模块名(全局唯一; 与依赖声明 / 日志 / 配置键一致)
     */
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    /**
     * @brief 模块对引擎 API 的版本要求(默认编译期常量, 与引擎握手)
     */
    [[nodiscard]] virtual uint32_t apiVersion() const noexcept { return PictorSubModuleApiVersion; }

    /**
     * @brief 模块自身版本(语义化; 供日志与兼容性判断)
     */
    [[nodiscard]] virtual SubModuleVersion moduleVersion() const noexcept { return {}; }

    // —— 生命周期节点(引擎驱动, 顺序与顶部图一致) ——

    /**
     * @brief 声明模块级依赖(加载顺序 / 级联失败); 默认无依赖
     */
    virtual void declareDependencies(ModuleDependencyBuilder& /*Deps*/) {}

    /**
     * @brief 注册自有子系统(所有权转移给引擎); 默认无子系统
     * @note 注册期不允许启动线程 / 分配 GPU 资产 —— 那些属于 onInitialize
     */
    virtual void registerSubsystems(ISubsystemRegistry& /*Registry*/) {}

    /**
     * @brief 模块级初始化(先于其子系统进入依赖图执行)
     * @return 业务失败走值通道; 引擎回滚已就绪部分并标记 Failed
     */
    virtual std::expected<void, infra::TaskError> onInitialize() = 0;

    /**
     * @brief 全局就绪点: 全部模块的全部子系统完成初始化后调用,
     *        经 Registry 完成跨模块接线
     * @param Registry 已就绪的子系统注册表(查找其它模块的子系统)
     * @return 失败走值通道; 引擎进入全局关闭流程
     */
    virtual std::expected<void, infra::TaskError> onPostInitialize(ISubsystemRegistry& Registry) {
        (void)Registry;
        return {};
    }

    /**
     * @brief 主循环每帧(引擎保证主线程独占调用)
     * @param DeltaSeconds 距上一帧的秒数
     * @return 帧级信号经值通道带出: QuitRequested = 正常退出; 其余为故障,
     *         由引擎立即停止循环并进入关闭流程
     */
    virtual std::expected<void, infra::TaskError> tick(float DeltaSeconds) {
        (void)DeltaSeconds;
        return {};
    }

    /**
     * @brief 全局关闭前广播(模块级逆序): 停止产生新工作 / 排空在途任务
     * @note noexcept —— 关闭路径不允许失败; 必须幂等
     */
    virtual void onPreShutdown() noexcept {}

    /**
     * @brief ⑧ 模块级释放(其子系统已逆拓扑关闭; 模块级逆序调用)
     * @note noexcept + 幂等 —— 回滚时可能被重复调用
     */
    virtual void onShutdown() noexcept = 0;
};

// —— C ABI 工厂(跨 DLL 边界的唯一入口) ——

// 导出可见性宏: 模块实现编译单元用它导出工厂符号.
#if defined(_WIN32)
#  define PICTOR_SUBMODULE_API __declspec(dllexport)
#else
#  define PICTOR_SUBMODULE_API __attribute__((visibility("default")))
#endif

using CreateSubModuleFn  = ISubModule* (*)();
using DestroySubModuleFn = void (*)(ISubModule*);

// 模块实现方在 .cpp 中调用一次(模块类名传入), 生成两个 C 链接导出:
//   extern "C" ISubModule* PictorCreateSubModule();
//   extern "C" void PictorDestroySubModule(ISubModule*);
// 引擎侧经 dlopen/LoadLibrary + dlsym/GetProcAddress 按同名符号取得.
#define PICTOR_IMPLEMENT_SUBMODULE(ModuleClass)                                      \
    extern "C" PICTOR_SUBMODULE_API pictor::ISubModule* PictorCreateSubModule() {    \
        return new ModuleClass();                                                    \
    }                                                                                \
    extern "C" PICTOR_SUBMODULE_API void PictorDestroySubModule(                     \
        pictor::ISubModule* Module) {                                                \
        delete Module;                                                               \
    }

} // namespace pictor
