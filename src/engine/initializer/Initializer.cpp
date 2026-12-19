//
// Initializer.cpp — 引擎初始化编排实现
//

#include <engine/initializer/Initializer.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderService.hpp>

#include <game/Game.hpp>

#include <cstdio>

// 已存在的真实子系统(渲染 = SDL 窗口 + Vulkan 后端)
#include <engine/renderer/Renderer.h>

DECLARE_LOG_CATEGORY(LogEngine, "#7E57C2");
DECLARE_LOG_CATEGORY(LogRender, "#26A69A");

namespace pictor {
namespace {

// 渲染子系统: SDL 窗口 + RHI 系统(设备/交换链/帧槽位 + RhiThread 提交线程).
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

        // RHI 系统: 后端/设备/交换链/帧槽位, 并启动 RhiThread(专用提交线程);
        // 交换链的全部操作(acquire/present/recreate)由 RhiThread 独占执行.
        if (!rhi::RhiSystem::self().initialize(Renderer->nativeWindowHandle(),
                                               Renderer->pixelWidth(), Renderer->pixelHeight(),
                                               2 /*frames in flight*/)) {
            Renderer.reset();
            return std::unexpected(infra::makeScopeFailedError("RHI 系统初始化失败(后端/表面不可用)"));
        }
        LOG_INFO(LogRender, "RHI 系统就绪(RhiThread 已启动, {} 帧在途)", 2);

        // mirfak 渲染服务: 设备侧缓存(着色器/材质/网格/UI) + 帧编排(RDG).
        // 渲染器子系统负责渲染执行; 场景数据由 gameplay 提供, 渲染服务只消费.
        mirfak::RenderSettings Settings;
        Settings.MaxFramesInFlight = rhi::RhiSystem::self().framesInFlight();
        if (!mirfak::RenderService::self().initialize(Settings)) {
            rhi::RhiSystem::self().shutdown();
            Renderer.reset();
            return std::unexpected(infra::makeScopeFailedError("mirfak 渲染服务初始化失败"));
        }
        LOG_INFO(LogRender, "渲染服务就绪(mirfak: RDG/材质/场景/UI)");
        return {};
    }

    void onShutdown() noexcept override {
        // 顺序: 排空在途帧(槽位 fence)-> 渲染服务缓存(管线/网格/UI)-> RHI;
        // gameplay 经逆拓扑先于本子系统关闭, 此时已无场景引用 GPU 资产.
        if (rhi::RhiSystem::self().isInitialized()) {
            rhi::RhiSystem::self().waitForAllFrames();
        }
        mirfak::RenderService::self().shutdown();
        rhi::RhiSystem::self().shutdown();
        Renderer.reset();
    }

    [[nodiscard]] render::Renderer& renderer() noexcept { return *Renderer; }

private:
    EngineConfig Config;                          // 成员命名: 无后置下划线
    std::unique_ptr<render::Renderer> Renderer;
};

// 游戏子系统: 引擎初始化末段拉起 Game(渲染资源创建 + 帧逻辑).
class GameplaySubsystem final : public IEngineSubsystem {
public:
    std::string_view name() const noexcept override { return "gameplay"; }

    void declare(DependencyBuilder& Deps) override {
        Deps.inStage(EStage::Gameplay);
        // Game 的渲染资源依赖 RHI 系统就绪(由 renderer 子系统负责启动)
        Deps.require("renderer", EReadiness::FullyReady);
    }

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& /*Ctx*/) override {
        Game = std::make_unique<pictor::Game>();
        if (!Game->initialize()) {
            Game->shutdown();   // 失败路径自清理(该节点不进入 Done, 回滚不会回调 onShutdown)
            Game.reset();
            return std::unexpected(infra::makeScopeFailedError("Game 初始化失败"));
        }
        return {};
    }

    void onShutdown() noexcept override {
        Game->shutdown();       // 逆拓扑保证先于 renderer(即先于 RHI 关闭)执行
        Game.reset();
    }

    [[nodiscard]] pictor::Game& game() noexcept { return *Game; }

private:
    std::unique_ptr<pictor::Game> Game;
};

// 按名字在已注册子系统里查找(初始化结束后用于缓存渲染/游戏指针).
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
    shutdown();
}

bool Initializer::PreInitialize(EngineConfig const& InConfig) {
    Config = InConfig;

    // ① 底层系统: 内存分配器 —— 必须在首次分配前配置
    infra::AllocatorFacade::configure(infra::AllocatorConfig{});
    // TODO: 从 EngineConfig 解析分配器参数(分片数 / 页保留 / 观测器绑定).

    // ② LOG 系统: 分级日志(程序控制台 + 文件 sink), 后台线程批量落盘.
    //    必须先于一切子系统输出; 启动失败则引导失败(引擎无处报告错误).
    runtime::Logger::Config LogConfig = runtime::Logger::DefaultConfig;
    LogConfig.FilePath = "pictor.log";
    LogConfig.MinimumLevel = runtime::levels::Trace;
    if (!runtime::Logger::self().start(LogConfig)) {
        std::fprintf(stderr, "[pictor] 日志系统启动失败\n");
        return false;
    }

    // ③ 任务线程池(之后 Task / TaskScope / Graph 才可用)
    TaskPool = std::make_unique<infra::WorkerPool>(infra::WorkerPoolConfig{
        .WorkerCount              = Config.WorkerCount,   // 0 = 硬件并发
        .EnablePrewarmThreadCache = true,
        .SpinCount                = 64,
    });

    Context.TaskPool = TaskPool.get();
    LOG_INFO(LogEngine, "底层系统就绪(内存分配器 / 日志 / 任务线程池)");
    return true;
}

std::expected<void, infra::TaskError> Initializer::initialize() {
    if (!TaskPool) {
        return std::unexpected(infra::makeScopeFailedError("必须先调用 PreInitialize"));
    }
    if (IsInitialized) {
        return std::unexpected(infra::makeScopeFailedError("引擎已初始化"));
    }

    // 阶段 B: 注册子系统并声明依赖
    registerSubsystems();

    // 阶段 C: 构建依赖图并并行执行
    auto Result = buildAndRun(std::chrono::seconds(120));
    if (!Result) {
        shutdownInitialized();   // 回滚已初始化子系统
        return Result;
    }

    // 缓存渲染/游戏指针供主循环驱动
    if (auto* Sub = findSubsystem(Subsystems, "renderer")) {
        RendererPtr = &static_cast<RendererSubsystem*>(Sub)->renderer();
    }
    if (auto* Sub = findSubsystem(Subsystems, "gameplay")) {
        GamePtr = &static_cast<GameplaySubsystem*>(Sub)->game();
    }

    IsInitialized = true;
    LOG_INFO(LogEngine, "引擎初始化完成");
    return {};
}

void Initializer::registerSubsystems() {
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
                LOG_WARNING(LogEngine, "子系统 '{}' 依赖缺失的 '{}', 已跳过", Decl.Name, Dep);
            }
        }
        // TODO: 软依赖(requireOptionally): 对方存在才加边, 缺失则本系统降级启动.

        Subsystems.push_back(std::move(Sub));
    }
    {
        auto Sub = std::make_unique<GameplaySubsystem>();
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

        for (std::string_view Dep : Decl.HardDeps) {
            auto Found = NodeByName.find(std::string(Dep));
            if (Found != NodeByName.end()) {
                InitBuilder.addDependency(Found->second, Node);
            } else {
                LOG_WARNING(LogEngine, "子系统 '{}' 依赖缺失的 '{}', 已跳过", Decl.Name, Dep);
            }
        }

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
    // TODO: LevelSubsystem     (关卡/玩家, Stage::Gameplay)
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

std::expected<void, infra::TaskError> Initializer::tick() {
    if (!RendererPtr || !GamePtr) {
        return std::unexpected(infra::makeScopeFailedError("渲染/游戏子系统未就绪"));
    }

    // 事件轮询: 窗口关闭/退出请求 -> QuitRequested, 主循环正常停止
    if (!RendererPtr->pollEvents()) {
        return std::unexpected(infra::makeQuitRequestedError("用户请求关闭窗口"));
    }

    // 窗口像素尺寸变化 -> 交换链重建(RhiThread 内执行)
    uint32_t ResizeWidth = 0, ResizeHeight = 0;
    if (RendererPtr->takePendingResize(ResizeWidth, ResizeHeight)) {
        rhi::RhiSystem::self().onResize(ResizeWidth, ResizeHeight);
    }

    // ③ 帧时间步进
    auto const Now = std::chrono::steady_clock::now();
    float const DeltaSeconds = LastTick
        ? std::chrono::duration<float>(Now - *LastTick).count()
        : 0.0f;
    LastTick = Now;

    // ④ 游戏逻辑: 场景数据由 Game 提供(更新 + UI 构建 + 提交),
    //    渲染由 mirfak::RenderService 执行; 指针输入经外壳翻译传入
    render::MouseState const Mouse = RendererPtr->takeMouseState();
    GamePtr->tick(DeltaSeconds, GameInput{
        .MouseX = Mouse.X,
        .MouseY = Mouse.Y,
        .LeftPressed = Mouse.Pressed,
        .LeftHeld = Mouse.Held,
    });

    // TODO: 运行期主线程命名队列 + 帮忙执行
    //       TaskPool->pumpNamed(infra::ENamedThread::Main);
    //       TaskPool->tryExecuteOne();
    return {};
}

void Initializer::shutdown() noexcept {
    shutdownInitialized();
    if (TaskPool) {
        TaskPool->requestStop();
        TaskPool.reset();
    }
    // LOG 系统最后停止(其余子系统日志均已落盘); 停止前输出关闭记录.
    LOG_INFO(LogEngine, "引擎已关闭");
    runtime::Logger::self().stop();
}

void Initializer::shutdownInitialized() noexcept {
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
    GamePtr = nullptr;
    Run.reset();
    IsInitialized = false;
}

} // namespace pictor
