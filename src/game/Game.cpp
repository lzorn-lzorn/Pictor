//
// Game.cpp — 游戏模块实现: 场景数据提供者 + 演示逻辑。
//
// 帧流程: Game::tick 更新场景(立方体自旋 + 卫星环绕)→ 投递
// mirfak::RenderService::submitFrame(场景交换包 + caelum 保留模式 UI,
// 非阻塞帧包; 录制在渲染线程)。UI 树来自 assets/ui/test_ui1.json
// (caelum UILoader, kebab-case 字段; 事件处理器经 UIHandlerRegistry)。
// Game 不触碰 RHI。

#include <game/Game.hpp>

#include <caelum/Root.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/UILoader.hpp>
#include <caelum/UIWindowLoader.hpp>
#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/widgets/TextWidget.hpp>

#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
#include <engine/module/UISubsystem.hpp>   // UISubsystem 位于 engine 侧, 仅引擎路径可链接
#endif

#include <infra/logger/Logger.hpp>
#include <infra/math/Quaternion.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/RenderService.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/scene/Primitives.hpp>

#include <cmath>

DECLARE_LOG_CATEGORY(LogGame, "#FFB74D");

namespace pictor {
namespace {

// 演示场景静态参数
constexpr float CubeHalfExtent = 0.6f;
constexpr float SatelliteOrbitRadius = 1.6f;
constexpr float PlaneHalfExtent = 4.0f;

} // namespace

// ============================ 生命周期 ======================================

bool Game::initialize() {
    // 渲染服务由 RendererSubsystem 初始化(renderer 就绪后 gameplay 才启动,
    // 依赖图保证); 这里只经 RenderBackend 注册网格资产。
    auto& Backend = mirfak::RenderService::self().backend();

    // ① 网格资产: 注册即上传(CPUToGPU 直写, 见 MeshRegistry 注释)
    CubeMesh = Backend.meshes().registerMesh(mirfak::scene::makeCube(CubeHalfExtent));
    SphereMesh = Backend.meshes().registerMesh(mirfak::scene::makeIcosphere(2, 0.35f));
    PlaneMesh = Backend.meshes().registerMesh(mirfak::scene::makePlane(PlaneHalfExtent));
    if (!CubeMesh.isValid() || !SphereMesh.isValid() || !PlaneMesh.isValid()) {
        LOG_ERROR(LogGame, "网格注册失败");
        shutdown();
        return false;
    }

    // ② 场景数据: 网格实例 + 主光 + 相机 + 天空 + 调试线
    Scene.Meshes.push_back(mirfak::scene::MeshComponent{
        .Mesh = CubeMesh,
        .LocalToWorld = { .Position = { 0.0f, CubeHalfExtent, 0.0f } },
        .BaseColor = { 0.85f, 0.45f, 0.25f, 1.0f },
    });
    Scene.Meshes.push_back(mirfak::scene::MeshComponent{   // 环绕的小卫星球
        .Mesh = SphereMesh,
        .LocalToWorld = { .Position = { SatelliteOrbitRadius, 0.6f, 0.0f } },
        .BaseColor = { 0.25f, 0.55f, 0.85f, 1.0f },
    });
    Scene.Meshes.push_back(mirfak::scene::MeshComponent{
        .Mesh = PlaneMesh,
        .LocalToWorld = {},
        .BaseColor = { 0.35f, 0.38f, 0.45f, 1.0f },
    });
    Scene.Lights.push_back(mirfak::scene::LightComponent{
        .Type = mirfak::scene::ELightType::Directional,
        .Color = { 1.0f, 1.0f, 1.0f },
        // 评审 2026-12-22 §3.3: 原 Intensity=3.0 且无 tone mapping, 地面
        // 漫反射(NoL≈0.81 × 3.0 × baseColor) >1 被钳白 → 降为 1.0.
        .Intensity = 1.0f,
        .Range = 100.0f,
        .InnerCone = 0.8f,
        .OuterCone = 0.9f,
        .Position = { 0.0f, 0.0f, 0.0f },
        .Direction = { 0.5f, 0.9f, 0.35f },
        .SourceRadius = 0.05f,
        .CastShadow = false,
        .Shadow = {},
    });
    Scene.Camera.Position = { 0.0f, 2.2f, 4.5f };
    Scene.Camera.LookAt = { 0.0f, 0.8f, 0.0f };
    Scene.Sky.FallbackColor = { 0.10f, 0.15f, 0.25f };
    Scene.Atmosphere.Enabled = false;
    Debug.addGrid(PlaneHalfExtent, 1.0f, { 0.25f, 0.28f, 0.35f, 0.6f });

    // caelum 保留模式 UI: UIRoot 由 UIModule 持有, GameModule 在跨模块接线时
    // 注入(initialize 时可能尚未注入, 由 setUIRoot 在注入后经 loadUI 建树).
    Initialized = true;
    LOG_INFO(LogGame, "游戏场景就绪(mirfak: 3 网格 / 主光 / 相机 / 调试线 / UI)");
    return true;
}

void Game::shutdown() noexcept {
    shutdownUI();
    // 场景数据归零; 网格/材质等 GPU 资产由渲染服务持有, 随 RendererSubsystem
    // 的逆拓扑关闭释放(本子系统先于 renderer 关闭, 依赖图保证)。
    CubeMesh = {};
    SphereMesh = {};
    PlaneMesh = {};
    Scene = {};
    Debug.clear();
    Initialized = false;
}

// ============================ caelum 保留模式 UI =============================

void Game::setUIRoot(caelum::ui::UIRoot* Root, mirfak::ui::UIDrawList* RetainedList,
                     UISubsystem* Ui) noexcept {
    UIRootPtr = Root;
    this->RetainedList = RetainedList;
    UISub = Ui;
    if (UIRootPtr && Initialized) {
        loadUI();   // 注入发生在 initialize 之后时, 立即建树
    }
}

void Game::loadUI() {
    // 资产路径搜索: 相对运行目录优先, 其次源码路径(开发便利; 正式资源流接入后
    // 由文件系统服务统一解析).
    static constexpr char const* JsonCandidates[] = {
        "assets/ui/test_ui1.json", "../assets/ui/test_ui1.json",
        "../../assets/ui/test_ui1.json", "../../../assets/ui/test_ui1.json",
    };
    std::expected<caelum::ui::UIWindowLoadResult, std::string> Loaded;
    for (char const* Path : JsonCandidates) {
        Loaded = caelum::ui::UIWindowLoader::loadFile(Path);
        if (Loaded) {
            LOG_INFO(LogGame, "UI 资产加载: {}", Path);
            break;
        }
    }
    if (!Loaded) {
        LOG_WARNING(LogGame, "test_ui1.json 加载失败(已尝试 assets/ui 等候选路径), 仅场景渲染");
        return;
    }
    for (std::string const& W : Loaded->Warnings) {
        LOG_WARNING(LogGame, "UI 加载告警: {}", W);
    }
#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
    // 窗口 schema 机制 → 平台窗口(title/size/min-max/层级/zorder/置顶/可调; A2).
    // 仅引擎路径存在 UISubsystem(engine 侧); 路径 B 无引擎, 跳过该接线.
    if (UISub) {
        UISub->applyWindowSchema(Loaded->Schema);
    }
#endif
    UITree = std::move(Loaded->Root);
    caelum::ui::Widget* Tree = UITree.get();
    // 加载出来的根 Canvas 铺满 UIRoot(拉伸锚点: 0,0 → 1,1; 根节点本身无 slot 可写).
    caelum::ui::CanvasSlot& RootSlot = UIRootPtr->addChildToCanvas(std::move(UITree));
    RootSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    RootSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});

    // 接线: json 的 on-click 处理器 id → UIHandlerRegistry(声明式交互,
    // 业务逻辑由 Game 注册实现; 当前阶段为占位: 记录日志确认链路).
    using caelum::ui::UIHandlerRegistry;
    auto& Handlers = UIHandlerRegistry::instance();
    Handlers.registerWidgetHandler("OnOpenDirectory", [](caelum::ui::UIWidgetEvent const&) {
        LOG_INFO(LogGame, "[test_ui1] OnOpenDirectory 触发(占位: 目录浏览窗口待接入)");
        return true;
    });
    Handlers.registerWidgetHandler("OnOpenFile", [](caelum::ui::UIWidgetEvent const&) {
        LOG_INFO(LogGame, "[test_ui1] OnOpenFile 触发(占位: 文件浏览窗口待接入)");
        return true;
    });
    Handlers.registerWidgetHandler("OnRecent", [](caelum::ui::UIWidgetEvent const&) {
        LOG_INFO(LogGame, "[test_ui1] OnRecent 触发(占位: 最近文件待接入)");
        return true;
    });

    // FPS 标签(界面左下角; tick 的每秒采样窗口刷新).
    if (caelum::ui::Widget* W = Tree->findById(caelum::intern("fpsLabel"))) {
        FpsLabel = dynamic_cast<caelum::ui::TextWidget*>(W);
    }

    UIReady = true;
    LOG_INFO(LogGame, "test_ui1.json 控件树已挂接(根子节点数: {})", Tree->getChildCount());
}

void Game::shutdownUI() noexcept {
    // 评审 2026-12-23 退出 SIGSEGV: 本模块注册的处理器 lambda 位于 libGame.so,
    // 模块卸载(ModuleManager 析构)后 UIHandlerRegistry 单例在进程退出时析构
    // std::function → 调用已卸载代码 → EXC_BAD_ACCESS. 关闭前必须注销.
    auto& Handlers = caelum::ui::UIHandlerRegistry::instance();
    Handlers.unregisterWidgetHandler("OnOpenDirectory");
    Handlers.unregisterWidgetHandler("OnOpenFile");
    Handlers.unregisterWidgetHandler("OnRecent");
    UIReady = false;
    UITree.reset();
    UIRootPtr = nullptr;
}

void Game::update(float DeltaSeconds) {
    SpinAngle += SpinSpeed * DeltaSeconds;
    Scene.Meshes[0].LocalToWorld.Rotation =
        infra::Quaternion::fromAxisAngle({ 0.0f, 1.0f, 0.0f }, SpinAngle);
    Scene.Meshes[1].LocalToWorld.Position = {
        SatelliteOrbitRadius * std::cos(SpinAngle * 0.7f),
        0.6f,
        SatelliteOrbitRadius * std::sin(SpinAngle * 0.7f) };
}

// ============================ 帧循环 ========================================

void Game::tick(float DeltaSeconds, GameInput const& Input) {
    if (!Initialized) {
        return;
    }
    try {
        update(DeltaSeconds);

        // 提交: caelum 保留模式列表(UIModule 每帧驱动重建)拷贝进帧包;
        // 评审 2026-12-22 实机: 帧包环满时跳过构建与投递(深拷贝 73KB 列表
        // 被拒后本地析构造成秒级停顿; 满环跳过使 tick 与渲染消费节奏对齐).
        if (mirfak::RenderService::self().hasFrameCapacity()) {
            mirfak::ui::UISubmission UISub;
            if (RetainedList && UIReady) {
                UISub.DrawLists.push_back(*RetainedList);
            }
            mirfak::scene::SceneSubmission Submission = mirfak::scene::SceneSubmission::fromScene(Scene);
            Submission.DebugLines = Debug;
            // W4: 非阻塞投递(帧包三槽轮转); 队列满/线程未运行返回 false 时丢帧
            // 且不打日志刷屏 —— 渲染线程滞后不得阻塞主线程事件泵/watchdog 心跳。
            if (!mirfak::RenderService::self().submitFrame(
                    std::move(Submission), std::move(UISub), FrameIndex++)) {
                // 丢帧(容量刚被抢占): 刻意静默, 下一帧继续投递。
            }
        }
        // 最近完成帧状态(渲染线程异步回传): DeviceLost 等语义保留。
        switch (mirfak::RenderService::self().lastFrameStatus()) {
            case mirfak::EFrameStatus::DeviceLost:
                LOG_ERROR(LogGame, "设备丢失, 渲染中止(需整体重建)");
                break;
            case mirfak::EFrameStatus::Rendered:
            case mirfak::EFrameStatus::Skipped:
            case mirfak::EFrameStatus::SwapchainOutOfDate:
                break;
        }

        // FPS 统计(每秒滑动窗口): 诊断日志.
        ++TickCounter;
        auto const FpsNow = std::chrono::steady_clock::now();
        if (FpsWindowStart == std::chrono::steady_clock::time_point{}) {
            FpsWindowStart = FpsNow;
        }
        double const FpsElapsed =
            std::chrono::duration<double>(FpsNow - FpsWindowStart).count();
        if (FpsElapsed >= 1.0) {
            uint64_t const Consumed = mirfak::RenderService::self().consumedFrames();
            RenderFps = static_cast<double>(Consumed - LastConsumedFrames) / FpsElapsed;
            LastConsumedFrames = Consumed;
            TickFps = static_cast<double>(TickCounter) / FpsElapsed;
            TickCounter = 0;
            FpsWindowStart = FpsNow;
            // 界面显示: 每秒刷新一次 fpsLabel(文本不变不重设, 避免逐帧失效重排).
            if (FpsLabel) {
                std::string const Label =
                    "FPS " + std::to_string(static_cast<int>(std::lround(RenderFps)));
                if (FpsLabel->text() != Label) {
                    FpsLabel->setText(Label);
                }
            }
            if (FpsLogCount < 10) {
                ++FpsLogCount;
                double GpuMs = 0.0;
                if (auto const GpuNs =
                        mirfak::RenderService::self().lastGpuFrameTimeNs()) {
                    GpuMs = *GpuNs / 1e6;
                }
                LOG_INFO(LogGame, "FPS 采样 {}: 渲染 {:.1f} / tick {:.1f} / GPU {:.2f}ms",
                         FpsLogCount, RenderFps, TickFps, GpuMs);
            }
        }
    } catch (std::exception const& E) {
        LOG_ERROR(LogGame, "tick 异常(单帧丢弃, 继续运行): {}", E.what());
    } catch (...) {
        LOG_ERROR(LogGame, "tick 未知异常(单帧丢弃, 继续运行)");
    }
}

} // namespace pictor
