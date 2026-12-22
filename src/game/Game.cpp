//
// Game.cpp — 游戏模块实现: 场景数据提供者 + 演示逻辑。
//
// 帧流程: Game::tick 更新场景(立方体自旋 + 卫星环绕)→ 构建 UI(立即模式,
// 输入驱动)→ 投递 mirfak::RenderService::submitFrame(场景交换包 + UI,
// 非阻塞帧包; 录制在渲染线程)。Game 不触碰 RHI。
//

#include <game/Game.hpp>

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/Image.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/Root.hpp>
#include <caelum/StringId.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <caelum/UILoader.hpp>

#include <infra/asset/texture/ImageFile.hpp>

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

void Game::setUIRoot(caelum::ui::UIRoot* Root, mirfak::ui::UIDrawList* RetainedList) noexcept {
    UIRootPtr = Root;
    this->RetainedList = RetainedList;
    if (UIRootPtr && Initialized) {
        loadUI();   // 注入发生在 initialize 之后时, 立即建树
    }
}

void Game::loadUI() {
    // 资产路径搜索: 相对运行目录优先, 其次源码路径(开发便利; 正式资源流接入后
    // 由文件系统服务统一解析).
    // 资产路径候选: 覆盖仓库根 / build 目录 / bin 目录等常见运行 CWD
    // (正式资产流接入后由文件系统服务统一解析).
    static constexpr char const* JsonCandidates[] = {
        "src/game/ui/MainMenu.ui.json", "ui/MainMenu.ui.json",
        "../src/game/ui/MainMenu.ui.json", "../../src/game/ui/MainMenu.ui.json",
        "../../../src/game/ui/MainMenu.ui.json",
    };
    std::expected<caelum::ui::UILoadResult, std::string> Loaded;
    for (char const* Path : JsonCandidates) {
        Loaded = caelum::ui::UILoader::loadFile(Path);
        if (Loaded) {
            LOG_INFO(LogGame, "UI 资产加载: {}", Path);
            break;
        }
    }
    if (!Loaded) {
        LOG_WARNING(LogGame, "UI 资产加载失败, 保留模式降级为仅立即模式(已尝试 src/game/ui 等候选路径)");
        return;
    }
    for (std::string const& W : Loaded->Warnings) {
        LOG_WARNING(LogGame, "UI 加载告警: {}", W);
    }
    UITree = std::move(Loaded->Root);
    caelum::ui::Widget* Tree = UITree.get();
    // 加载出来的根 Canvas 铺满 UIRoot(拉伸锚点: 0,0 → 1,1; 根节点本身无 slot 可写).
    caelum::ui::CanvasSlot& RootSlot = UIRootPtr->addChildToCanvas(std::move(UITree));
    RootSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    RootSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});

    // 接线: JSON 只描述结构/外观, 交互逻辑由 Game 订阅(能力边界演示).
    using caelum::ui::Button;
    using caelum::ui::ImageWidget;
    using caelum::ui::TextWidget;
    using caelum::ui::Widget;
    auto as = [&Tree]<class T>(char const* Id, T** Out) {
        if (Widget* W = Tree->findById(caelum::intern(Id))) {
            *Out = dynamic_cast<T*>(W);
            return *Out != nullptr;
        }
        return false;
    };
    Button* Pause = nullptr;
    Button* Speed = nullptr;
    Button* Reset = nullptr;
    Button* Fill = nullptr;
    Button* Visible = nullptr;
    Button* Rotate = nullptr;
    Button* Preset = nullptr;
    Button* Opacity = nullptr;
    as("btnPause", &Pause);
    as("btnSpeed", &Speed);
    as("btnReset", &Reset);
    as("btnFill", &Fill);
    as("btnVisible", &Visible);
    as("btnRotate", &Rotate);
    as("btnPreset", &Preset);
    as("btnOpacity", &Opacity);
    as("capabilityPanel", &CapPanel);
    as("badge", &BadgeWidget);
    as("icon", &Icon);
    as("stateSummary", &StateText);

    if (Pause) {
        Pause->click().subscribe([this] {
            SpinSpeed = SpinSpeed > 0.0f ? 0.0f : 1.0f;
            syncUIState();
        });
    }
    if (Speed) {
        Speed->click().subscribe([this] {
            SpinSpeed = SpinSpeed >= 4.0f ? 1.0f : SpinSpeed + 1.0f;
            syncUIState();
        });
    }
    if (Reset) {
        Reset->click().subscribe([this] {
            SpinSpeed = 1.0f;
            SpinAngle = 0.0f;
            syncUIState();
        });
    }
    if (Fill)   Fill->click().subscribe([this] { cycleFillMode(); });
    if (Visible) Visible->click().subscribe([this] { togglePanelVisibility(); });
    if (Rotate) Rotate->click().subscribe([this] { toggleRotate(); });
    if (Preset) Preset->click().subscribe([this] { cycleBadgePreset(); });
    if (Opacity) Opacity->click().subscribe([this] { cycleOpacity(); });

    // 图片数据来自运行时注入: assets/001.jpeg(边界: 描述文件不含图片路径).
    auto loadImageFile = [&](char const* Path) -> std::shared_ptr<caelum::ui::Image> {
        for (char const* Prefix : { "", "../", "../../", "../../../" }) {
            auto Loaded = infra::texture::loadFromFile(std::string(Prefix) + Path);
            if (Loaded) {
                LOG_INFO(LogGame, "图片加载: {}{}", Prefix, Path);
                auto Img = std::make_shared<caelum::ui::Image>(Loaded->Width, Loaded->Height);
                Img->copyFrom(Loaded->Pixels);
                return Img;
            }
        }
        return nullptr;
    };
    std::shared_ptr<caelum::ui::Image> const Photo = loadImageFile("assets/001.jpeg");
    if (!Photo) {
        LOG_WARNING(LogGame, "assets/001.jpeg 解码失败, 图片控件降级为纯色");
    }
    if (Icon) {
        Icon->setImage(Photo);
    }
    if (auto* Badge = dynamic_cast<ImageWidget*>(BadgeWidget)) {
        Badge->setImage(Photo);
    }
    if (auto* PhotoWidget = dynamic_cast<ImageWidget*>(Tree->findById(caelum::intern("photoPanel")))) {
        if (Photo) {
            PhotoWidget->setImage(Photo);
        }
    }

    UIReady = true;
    syncUIState();
    LOG_INFO(LogGame, "保留模式控件树已挂接(能力演示: 填充/可见性/旋转/预设/透明度/Z 序)");
    LOG_INFO(LogGame, "UI 根子节点数: {}", Tree->getChildCount());
}

void Game::syncUIState() {
    static constexpr char const* FillNames[] = {"stretch", "repeat", "center"};
    static constexpr char const* VisibilityNames[] = {"visible", "hidden", "collapsed"};
    static constexpr char const* PresetNames[] = {"center", "bottomRight", "topLeft"};
    if (StateText) {
        std::string const Text =
            std::string("填充 ") + FillNames[FillModeIndex] +
            " · 面板 " + VisibilityNames[VisibilityIndex] +
            " · 旋转 " + (RotateEnabled ? "on" : "off") +
            " · 预设 " + PresetNames[BadgePresetIndex] +
            " · 场景速度 " + std::to_string(SpinSpeed) + "x" +
            " · FPS " + std::to_string(static_cast<int>(std::lround(RenderFps)));
        // 文本未变不重设(评审 2026-12-22 实机: setText 无条件失效 IVisual,
        // 逐帧同文本重设导致全树逐帧重排/重绘 —— FPS 文本 1s 变一次即可).
        if (StateText->text() != Text) {
            StateText->setText(Text);
        }
    }
}

void Game::cycleFillMode() {
    FillModeIndex = (FillModeIndex + 1) % 3;
    static constexpr caelum::ui::EImageFillMode Modes[] = {
        caelum::ui::EImageFillMode::Stretch,
        caelum::ui::EImageFillMode::Repeat,
        caelum::ui::EImageFillMode::Center};
    if (Icon) {
        Icon->setFillMode(Modes[FillModeIndex]);
    }
    syncUIState();
}

void Game::togglePanelVisibility() {
    VisibilityIndex = (VisibilityIndex + 1) % 3;
    static constexpr caelum::ui::EVisibility States[] = {
        caelum::ui::EVisibility::Visible,
        caelum::ui::EVisibility::Hidden,
        caelum::ui::EVisibility::Collapsed};
    if (CapPanel) {
        CapPanel->setVisibility(States[VisibilityIndex]);
    }
    syncUIState();
}

void Game::toggleRotate() {
    RotateEnabled = !RotateEnabled;
    syncUIState();
}

void Game::cycleBadgePreset() {
    BadgePresetIndex = (BadgePresetIndex + 1) % 3;
    static constexpr caelum::ui::LayoutPreset Presets[] = {
        caelum::ui::LayoutPreset::Center,
        caelum::ui::LayoutPreset::BottomRight,
        caelum::ui::LayoutPreset::TopLeft};
    if (BadgeWidget && BadgeWidget->slot()) {
        if (auto* Slot = BadgeWidget->slot()->asPanelSlot()) {
            caelum::ui::Layout L;
            L.setPreset(Presets[BadgePresetIndex]);
            Slot->setLayout(L);
        }
    }
    syncUIState();
}

void Game::cycleOpacity() {
    OpacityIndex = (OpacityIndex + 1) % 3;
    static constexpr float Opacities[] = {1.0f, 0.35f, 0.7f};
    if (BadgeWidget) {
        BadgeWidget->setOpacity(Opacities[OpacityIndex]);
    }
    syncUIState();
}

void Game::updateUI(float DeltaSeconds) {
    if (!UIRootPtr || !BadgeWidget) {
        return;
    }
    // 旋转动画: 逐帧渲染变换(演示保留模式经失效链驱动动画; 每帧只失效徽标).
    if (RotateEnabled) {
        BadgeAngle += DeltaSeconds * 1.6f;
        BadgeWidget->setRenderTransform({{1.0f, 1.0f}, BadgeAngle, {0.0f, 0.0f}, {0.5f, 0.5f}});
    }
}


void Game::shutdownUI() noexcept {
    UIReady = false;
    UITree.reset();
    UIRootPtr = nullptr;
    CapPanel = nullptr;
    BadgeWidget = nullptr;
    Icon = nullptr;
    StateText = nullptr;
}

// ============================ 帧循环 ========================================

void Game::tick(float DeltaSeconds, GameInput const& Input) {
    if (!Initialized) {
        return;
    }
    try {
        update(DeltaSeconds);
        updateUI(DeltaSeconds);   // 保留模式 UI 状态推进(旋转动画等)

        // 提交: 保留模式(caelum→mirfak 平移后的列表) + 原控制窗口(立即模式)
        // 合并进同一张绘制列表 —— UISub 为本帧游戏线程构建的拷贝, 可整体
        // move 进帧包(渲染线程独占消费; 不引用游戏线程持有的 caelum 列表)。
        // 评审 2026-12-22 实机: 帧包环满时**跳过构建与投递**(此前每帧先深
        // 拷贝 73KB 列表, 被拒后在本地析构 —— 调试分配器隔离区销毁 + 排空
        // 秒级停顿, 实测 42fps 卡顿); 满环跳过使 tick 与渲染消费节奏对齐,
        // 稳态不再产生被拒路径的列表 churn.
        if (mirfak::RenderService::self().hasFrameCapacity()) {
            // 评审 P0-3: 控制窗口仅输入变化时才置 Changed(此前每帧 Changed=true
            // 强制重传, 保留模式缓冲复用被架空).
            bool const InputChanged = !(Input == LastInput);
            LastInput = Input;
            mirfak::ui::UISubmission UISub;
            if (RetainedList && UIReady) {
                mirfak::ui::UIDrawList Merged = *RetainedList;
                appendImmediateUI(Merged, Input, InputChanged);
                UISub.DrawLists.push_back(std::move(Merged));
            } else {
                UISub = buildUI(Input);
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
                break;
            case mirfak::EFrameStatus::Skipped:
            case mirfak::EFrameStatus::SwapchainOutOfDate:
                break;   // 跳帧/交换链重建由渲染服务内部处理
        }

        // FPS 统计(每秒滑动窗口): 界面显示 + 启动后前 10 秒每秒写日志(诊断).
        // 渲染帧数 = 渲染线程已消费帧包数的差分 —— lastFrameStatus 是粘性
        // 状态, 高频轮询直接计数会把同一状态重复统计(实测"渲染==tick"假象).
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

// 把立即模式控制窗口追加到保留模式绘制列表尾部(同坐标空间; 顶点/索引平移).
void Game::appendImmediateUI(mirfak::ui::UIDrawList& Merged, GameInput const& Input,
                             bool InputChanged) {
    mirfak::ui::UISubmission const Immediate = buildUI(Input);
    if (Immediate.DrawLists.empty()) {
        return;
    }
    mirfak::ui::UIDrawList const& Src = Immediate.DrawLists.front();
    if (Src.Commands.empty()) {
        return;
    }
    uint32_t const VBase = static_cast<uint32_t>(Merged.Vertices.size());
    uint32_t const IBase = static_cast<uint32_t>(Merged.Indices.size());
    Merged.Vertices.insert(Merged.Vertices.end(), Src.Vertices.begin(), Src.Vertices.end());
    Merged.Indices.reserve(IBase + Src.Indices.size());
    for (uint32_t I : Src.Indices) {
        Merged.Indices.push_back(VBase + I);
    }
    for (mirfak::ui::UIDrawCommand const& C : Src.Commands) {
        mirfak::ui::UIDrawCommand OutCmd = C;
        OutCmd.FirstVertex += VBase;
        OutCmd.FirstIndex += IBase;
        Merged.Commands.push_back(OutCmd);
    }
    // 评审 P0-3: 输入变化才置脏(与保留列表自身的 Changed 取或; 输入不变时
    // 合并产物与上帧逐字节一致, 可复用 GPU 缓冲).
    Merged.Changed = Merged.Changed || InputChanged;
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

// ====================== 立即模式 UI(保留模式树的可见预览) ====================

mirfak::ui::UISubmission Game::buildUI(GameInput const& Input) {
    // 逻辑尺寸 = 窗口逻辑点尺寸(输入同为逻辑点; 高 DPI 由渲染层换算像素).
    float FrameWidth = Input.ScreenWidth;
    float FrameHeight = Input.ScreenHeight;
    if (FrameWidth <= 0 || FrameHeight <= 0) {
        FrameWidth = static_cast<float>(rhi::RhiSystem::self().swapchainWidth());
        FrameHeight = static_cast<float>(rhi::RhiSystem::self().swapchainHeight());
    }
    UI.begin(
        FrameWidth, FrameHeight,
        mirfak::ui::ImmediateContext::Input{
            Input.MouseX, Input.MouseY, Input.LeftPressed, Input.LeftHeld });
    {
        bool Open = true;
        if (UI.beginWindow("Mirfak", { 24.0f, 24.0f, 280.0f, 200.0f }, &Open)) {
            UI.slider({ 12.0f, 40.0f, 256.0f, 24.0f }, &SpinSpeed, 0.0f, 4.0f);
            UI.progressBar({ 12.0f, 78.0f, 256.0f, 14.0f },
                           std::fmod(SpinAngle, 6.2832f) / 6.2832f);
            UI.separatorH(108.0f, 256.0f);
            if (UI.button({ 12.0f, 122.0f, 90.0f, 26.0f })) {
                SpinAngle = 0.0f;      // 点击复位旋转
            }
            UI.drawRect({ 118.0f, 122.0f, 26.0f, 26.0f },
                        { 0.85f, 0.45f, 0.25f, 1.0f }, 4.0f);   // 立方体基色色块
        }
        UI.endWindow();

    }
    UI.end();


    mirfak::ui::UISubmission Sub;
    Sub.DrawLists.push_back(UI.drawList());
    return Sub;
}

} // namespace pictor
