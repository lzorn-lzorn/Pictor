//
// Initializer.cpp — 引擎初始化器实现(引导 + 子系统依赖图)
//

#include <engine/initializer/Initializer.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/memory/MemoryAllocator.hpp>

#include <cstdio>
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

bool Initializer::PreInitialize(EngineConfig const& InConfig) {
    Config = InConfig;

    // 底层系统: 内存分配器 —— 必须在首次分配前配置
    infra::AllocatorFacade::configure(infra::AllocatorConfig{});
    // TODO: 从 EngineConfig 解析分配器参数(分片数 / 页保留 / 观测器绑定).

    // LOG 系统: 分级日志(程序控制台 + 文件 sink), 后台线程批量落盘.
    //    必须先于一切子系统输出; 启动失败则引导失败(引擎无处报告错误).
    runtime::Logger::Config LogConfig = runtime::Logger::DefaultConfig;
    LogConfig.FilePath = "pictor.log";
    LogConfig.MinimumLevel = runtime::levels::Trace;
    if (!runtime::Logger::self().start(LogConfig)) {
        std::fprintf(stderr, "[pictor] 日志系统启动失败\n");
        return false;
    }

    // 任务线程池(之后 Task / TaskScope / Graph 才可用)
    TaskPool = std::make_unique<infra::WorkerPool>(infra::WorkerPoolConfig{
        .WorkerCount              = Config.WorkerCount,   // 0 = 硬件并发
        .EnablePrewarmThreadCache = true,
        .SpinCount                = 64,
    });

    Context.TaskPool = TaskPool.get();
    LOG_INFO(LogEngine, "底层系统就绪(内存分配器 / 日志 / 任务线程池)");
    return true;
}

std::expected<void, infra::TaskError> Initializer::runSubsystems() {
    if (!TaskPool) {
        return std::unexpected(infra::makeScopeFailedError("必须先调用 PreInitialize"));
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
    infra::GraphRunResult Result = Run->doRunSync(*TaskPool, /*Stop=*/{}, Timeout);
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
}

void Initializer::shutdown() noexcept {
    shutdownSubsystems();
    if (TaskPool) {
        TaskPool->requestStop();
        TaskPool.reset();
    }
    // LOG 系统最后停止(其余子系统日志均已落盘); 停止前输出关闭记录.
    LOG_INFO(LogEngine, "引擎已关闭");
    runtime::Logger::self().stop();
}

} // namespace pictor
