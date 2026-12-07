//
// Initializer.cpp — 引擎初始化编排实现
//

#include <runtime/engine/Initializer.hpp>

#include <infra/memory/MemoryAllocator.hpp>

#include <cstdio>

// 已存在的真实子系统(渲染 = SDL 窗口 + Vulkan 后端)
#include <runtime/renderer/Renderer.h>

namespace pictor::runtime {
namespace {

// ============================ 具体子系统 ====================================

// 渲染子系统: 包装 SDL 窗口 + Vulkan 后端(主线程亲和).
class RendererSubsystem final : public IEngineSubsystem {
public:
    explicit RendererSubsystem(EngineConfig const& InConfig) : Config(InConfig) {}

    std::string_view name() const noexcept override { return "renderer"; }

    // SDL 窗口 + Vulkan 实例/设备/交换链必须在主线程创建
    infra::ENamedThread affinity() const noexcept override { return infra::ENamedThread::Main; }

    void declare(DependencyBuilder& Deps) override {
        Deps.inStage(EStage::Presentation);
        // TODO: 待 PlatformSubsystem(窗口/输入)落地后, 渲染改为
        //       Deps.require("platform", EReadiness::CoreReady);
        //       当前窗口职责暂留在本子系统内部.
    }

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& /*Ctx*/) override {
        // 异常(如 SDL/Vulkan 初始化失败)由图的节点 thunk 捕获并转为 NodeFailed,
        // 触发可达后继取消.
        Renderer = std::make_unique<render::Renderer>(Config.Title, Config.WindowWidth, Config.WindowHeight);
        return {};
    }

    void onShutdown() noexcept override { Renderer.reset(); }

    [[nodiscard]] render::Renderer& renderer() noexcept { return *Renderer; }

private:
    EngineConfig Config;                          // 成员命名: 无后置下划线
    std::unique_ptr<render::Renderer> Renderer;
};

// 按名字在已注册子系统里查找(初始化结束后用于缓存渲染指针).
[[nodiscard]] IEngineSubsystem* findSubsystem(
    std::vector<std::unique_ptr<IEngineSubsystem>> const& Subsystems,
    std::string_view Name) {
    for (auto const& Sub : Subsystems) {
        if (Sub->name() == Name) {
            return Sub.get();
        }
    }
    return nullptr;
}

} // namespace

// ============================ 生命周期 ======================================

Initializer::Initializer()
    : InitBuilder("engine_init") {
}

Initializer::~Initializer() {
    Shutdown();
}

bool Initializer::PreInitialize(EngineConfig const& InConfig) {
    Config = InConfig;

    // ① 内存分配器: 必须在首次分配前配置
    infra::AllocatorFacade::configure(infra::AllocatorConfig{});
    // TODO: 从 EngineConfig 解析分配器参数(分片数 / 页保留 / 观测器绑定).

    // ② 日志系统
    // TODO: LoggingSubsystem —— 分级日志 + 控制台/文件 sink; 目前用 std::fprintf 兜底.

    // ③ 任务线程池(之后 Task / TaskScope / Graph 才可用)
    TaskPool = std::make_unique<infra::WorkerPool>(infra::WorkerPoolConfig{
        .WorkerCount              = Config.WorkerCount,   // 0 = 硬件并发
        .EnablePrewarmThreadCache = true,
        .SpinCount                = 64,
    });

    Context.TaskPool = TaskPool.get();
    return true;
}

std::expected<void, infra::TaskError> Initializer::Initialize() {
    if (!TaskPool) {
        return std::unexpected(infra::makeScopeFailedError("必须先调用 PreInitialize"));
    }
    if (IsInitialized) {
        return std::unexpected(infra::makeScopeFailedError("引擎已初始化"));
    }

    // 阶段 B: 注册子系统并声明依赖
    RegisterSubsystems();

    // 阶段 C: 构建依赖图并并行执行
    auto Result = BuildAndRun(std::chrono::seconds(120));
    if (!Result) {
        ShutdownInitialized();   // 回滚已初始化子系统
        return Result;
    }

    // 缓存渲染器指针供主循环驱动
    if (auto* Sub = findSubsystem(Subsystems, "renderer")) {
        RendererPtr = &static_cast<RendererSubsystem*>(Sub)->renderer();
    }

    IsInitialized = true;
    std::fprintf(stderr, "[pictor] 引擎初始化完成\n");
    return {};
}

void Initializer::RegisterSubsystems() {
    // —— 真实子系统 ——
    {
        auto Sub = std::make_unique<RendererSubsystem>(Config);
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
                std::fprintf(stderr, "[pictor] 警告: 子系统 '%s' 依赖缺失的 '%s', 已跳过\n",
                             Decl.Name.data(), Dep.data());
            }
        }
        // TODO: 软依赖(requireOptionally): 对方存在才加边, 缺失则本系统降级启动.

        Subsystems.push_back(std::move(Sub));
    }

    // —— 缺失子系统(TODO): 待实现后在此按同样方式注册 ——
    // TODO: PlatformSubsystem  (窗口/输入/文件系统/网络, Stage::Platform)
    //       —— 拆分 Renderer 的 SDL 窗口职责, 渲染改为 require("platform").
    // TODO: ConfigSubsystem    (infra::serde 配置加载, Stage::Foundation)
    // TODO: AssetSubsystem     (资源流式加载; 异步用 JobContext::addExtraDependency,
    //                           Stage::Foundation)
    // TODO: AudioSubsystem     (Stage::Presentation)
    // TODO: UiSubsystem        (Stage::Presentation)
    // TODO: PhysicsSubsystem   (Stage::Simulation)
    // TODO: ScriptSubsystem    (脚本 VM, Stage::Simulation)
    // TODO: WorldSubsystem     (Stage::Simulation)
    // TODO: GameplaySubsystem  (关卡/玩家/游戏逻辑, Stage::Gameplay)
}

std::expected<void, infra::TaskError> Initializer::BuildAndRun(std::chrono::milliseconds Timeout) {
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

bool Initializer::Tick() {
    if (!RendererPtr) {
        return false;
    }
    // 事件轮询(返回 false 表示请求退出)
    if (!RendererPtr->pollEvents()) {
        return false;
    }
    // 渲染一帧
    RendererPtr->drawFrame();

    // TODO: 运行期主线程命名队列 + 帮忙执行
    //       TaskPool->pumpNamed(infra::ENamedThread::Main);
    //       TaskPool->tryExecuteOne();
    return true;
}

void Initializer::Shutdown() noexcept {
    ShutdownInitialized();
    if (TaskPool) {
        TaskPool->requestStop();
        TaskPool.reset();
    }
}

void Initializer::ShutdownInitialized() noexcept {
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
    RendererPtr = nullptr;
    Run.reset();
    IsInitialized = false;
}

} // namespace pictor::runtime
