//
// Initializer.cpp — 引擎初始化器实现(子系统依赖图)
//

#include <engine/initializer/Initializer.hpp>

#include <infra/logger/Logger.hpp>

#include <memory>

DECLARE_LOG_CATEGORY(LogEngine, "#7E57C2");

namespace pictor {
namespace {

// 子系统注册表实现: 模块上交的子系统所有权与查找(与 Initializer 同 TU,
// runSubsystems 直接遍历 Subsystems 构建图).
class SubsystemRegistryImpl final : public ISubsystemRegistry {
public:
    void add(std::unique_ptr<IEngineSubsystem> Subsystem) override {
        Subsystems.push_back(std::move(Subsystem));
    }

    IEngineSubsystem* find(std::string_view const Name) noexcept override {
        for (auto const& Sub : Subsystems) {
            if (Sub->name() == Name) {
                return Sub.get();
            }
        }
        return nullptr;
    }

    std::vector<std::unique_ptr<IEngineSubsystem>> Subsystems;
};

} // namespace

// ============================ 生命周期 ======================================

Initializer::Initializer()
    : InitBuilder("engine_init") {
    Registry = std::make_unique<SubsystemRegistryImpl>();
}

Initializer::~Initializer() {
    shutdown();
}

void Initializer::bootstrap(EngineConfig const& InConfig, infra::InfraDriver& InDriver) {
    Config = InConfig;
    Driver = &InDriver;
    Context.TaskPool = &InDriver.getTaskPool();
    LOG_INFO(LogEngine, "引擎层就绪(底座由 InfraDriver 提供: 内存/日志/任务池/窗口/RHI)");
}

std::expected<void, infra::TaskError> Initializer::runSubsystems() {
    if (!Driver) {
        return std::unexpected(infra::makeScopeFailedError("必须先调用 bootstrap"));
    }
    if (IsInitialized) {
        return std::unexpected(infra::makeScopeFailedError("引擎已初始化"));
    }

    // 阶段 B: 各模块已把子系统注册进注册表, 这里统一声明依赖并建图节点.
    auto& Subs = static_cast<SubsystemRegistryImpl&>(*Registry).Subsystems;
    for (auto const& Sub : Subs) {
        SubsystemDecl Decl;
        Decl.Name = Sub->name();
        {
            DependencyBuilder Deps(Decl);
            Sub->declare(Deps);
        }

        infra::NodeId Node = InitBuilder.addNode(Decl.Name, initSubsystemThunk, infra::GraphNodeOptions{
            .Priority = Sub->priority(),
            .Affinity = Sub->affinity(),
            .User     = Sub.get(),
        });
        NodeByName.emplace(std::string(Decl.Name), Node);
        SubsystemByIndex.emplace(Node.Index, Sub.get());

        // 硬依赖: 缺失的子系统名在构建期校验失败, 这里对 TODO 的依赖显式跳过.
        for (std::string_view Dep : Decl.HardDeps) {
            auto Found = NodeByName.find(std::string(Dep));
            if (Found != NodeByName.end()) {
                InitBuilder.addDependency(Found->second, Node);
            } else {
                // TODO: 硬依赖缺失应视为构建错误(而非静默跳过); 待平台子系统落地后收紧.
                LOG_WARNING(LogEngine, "子系统 '{}' 依赖缺失的 '{}', 已跳过", Decl.Name, Dep);
            }
        }
        // TODO: 软依赖(requireOptionally): 对方存在才加边, 缺失则本系统降级启动.
    }

    // 阶段 C: 构建依赖图并并行执行
    auto Result = buildAndRun(std::chrono::seconds(120));
    if (!Result) {
        shutdownSubsystems();   // 回滚已初始化子系统
        return Result;
    }

    IsInitialized = true;
    LOG_INFO(LogEngine, "引擎初始化完成");
    return {};
}

std::expected<void, infra::TaskError> Initializer::buildAndRun(std::chrono::milliseconds Timeout) {
    InitGraph = InitBuilder.build();
    if (!InitGraph.isValid()) {
        return std::unexpected(infra::makeGraphBuildError(std::string(InitGraph.getBuildError())));
    }

    // 逆拓扑: 后初始化的先关闭
    auto Topo = InitGraph.getStableTopo();
    ShutdownOrder.assign(Topo.rbegin(), Topo.rend());

    Run.emplace(InitGraph);
    infra::GraphRunResult Result = Run->doRunSync(Driver->getTaskPool(), /*Stop=*/{}, Timeout);
    if (!Result.Succeeded) {
        return std::unexpected(Result.Failures.empty()
            ? infra::makeScopeFailedError("引擎初始化失败")
            : Result.Failures.front());
    }
    return {};
}

void Initializer::shutdownSubsystems() noexcept {
    // 逆拓扑关闭: 只关"确已 Done"的子系统(部分失败的回滚同理)
    for (infra::NodeId Node : ShutdownOrder) {
        if (Run && Run->getNodeState(Node) != infra::ENodeState::Done) {
            continue;
        }
        auto Found = SubsystemByIndex.find(Node.Index);
        if (Found != SubsystemByIndex.end()) {
            Found->second->onShutdown();
        }
    }
    SubsystemByIndex.clear();
    Run.reset();
    IsInitialized = false;
    // 子系统对象必须在动态模块卸载前销毁: 其析构函数/虚表位于模块内(game 的
    // GameplaySubsystem 在 libGame 中), 若拖到 Initializer 析构(模块句柄已释放),
    // 退出时会在 default_delete<IEngineSubsystem> 里跳进已卸载代码 —— SIGSEGV.
    // 幂等防护(2026-12-22 实机 SIGSEGV): Engine::shutdown 顺序为
    //   ModuleManager::shutdown → Initializer::shutdown(Registry.reset)
    //   → ~ModuleManager → ModuleManager::shutdown 再次调用本函数 —— 第三次
    // 调用时 Registry 已为 null, 解引用空注册表读 Subsystems.__end_(偏移 0x10)
    // 即 EXC_BAD_ACCESS. 空注册表说明子系统对象已随注册表释放, 直接跳过.
    if (Registry) {
        static_cast<SubsystemRegistryImpl&>(*Registry).Subsystems.clear();
    }
}

void Initializer::shutdown() noexcept {
    if (ShutdownDone) {
        return;   // 引擎显式 shutdown 与 ~Initializer 兜底会各调用一次, 去重
    }
    ShutdownDone = true;
    shutdownSubsystems();
    // 注册表析构: 子系统对象在此释放(而非 ~Initializer 的成员逆序)。顺序约束
    // 见 Engine::shutdown —— GameplaySubsystem 代码位于 game.dll, 必须在该库
    // 卸载(ModuleManager 析构)之前析构, 否则 delete 跳入已卸载库(0xC0000005)。
    Registry.reset();
    // 任务池 / 日志归 InfraDriver 所有, 由其逆序关闭 —— 引擎层不越权.
    LOG_INFO(LogEngine, "引擎已关闭");
}

} // namespace pictor
