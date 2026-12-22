//
// Game.cpp — 游戏模块实现: 场景数据提供者 + 演示逻辑。
//
// 帧流程: Game::tick 更新场景(立方体自旋 + 卫星环绕)→ 构建 UI(立即模式,
// 输入驱动)→ 投递 mirfak::RenderService::submitFrame(场景交换包 + UI,
// 非阻塞帧包; 录制在渲染线程)。Game 不触碰 RHI。
//

#include <game/Game.hpp>

#include <caelum/Button.hpp>
#include <caelum/Image.hpp>
#include <caelum/ImageWidget.hpp>
#include <caelum/Root.hpp>
#include <caelum/StringId.hpp>
#include <caelum/TextWidget.hpp>
#include <caelum/UiLoader.hpp>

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
        .Intensity = 3.0f,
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

    // caelum 保留模式 UI: UiRoot 由 UiModule 持有, GameModule 在跨模块接线时
    // 注入(initialize 时可能尚未注入, 由 setUiRoot 在注入后经 loadUi 建树).
    Initialized = true;
    LOG_INFO(LogGame, "游戏场景就绪(mirfak: 3 网格 / 主光 / 相机 / 调试线 / UI)");
    return true;
}

void Game::shutdown() noexcept {
    shutdownUi();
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

void Game::setUiRoot(caelum::ui::UiRoot* Root, mirfak::ui::UIDrawList* RetainedList) noexcept {
    UiRootPtr = Root;
    this->RetainedList = RetainedList;
    if (UiRootPtr && Initialized) {
        loadUi();   // 注入发生在 initialize 之后时, 立即建树
    }
}

void Game::loadUi() {
    // 资产路径搜索: 相对运行目录优先, 其次源码路径(开发便利; 正式资源流接入后
    // 由文件系统服务统一解析).
    // 资产路径候选: 覆盖仓库根 / build 目录 / bin 目录等常见运行 CWD
    // (正式资产流接入后由文件系统服务统一解析).
    static constexpr char const* JsonCandidates[] = {
        "src/game/ui/MainMenu.ui.json", "ui/MainMenu.ui.json",
        "../src/game/ui/MainMenu.ui.json", "../../src/game/ui/MainMenu.ui.json",
        "../../../src/game/ui/MainMenu.ui.json",
    };
    std::expected<caelum::ui::UiLoadResult, std::string> Loaded;
    for (char const* Path : JsonCandidates) {
        Loaded = caelum::ui::UiLoader::loadFile(Path);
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
    UiTree = std::move(Loaded->Root);
    caelum::ui::Widget* Tree = UiTree.get();
    // 加载出来的根 Canvas 铺满 UiRoot(拉伸锚点: 0,0 → 1,1; 根节点本身无 slot 可写).
    caelum::ui::CanvasSlot& RootSlot = UiRootPtr->addChildToCanvas(std::move(UiTree));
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
            syncUiState();
        });
    }
    if (Speed) {
        Speed->click().subscribe([this] {
            SpinSpeed = SpinSpeed >= 4.0f ? 1.0f : SpinSpeed + 1.0f;
            syncUiState();
        });
    }
    if (Reset) {
        Reset->click().subscribe([this] {
            SpinSpeed = 1.0f;
            SpinAngle = 0.0f;
            syncUiState();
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

    UiReady = true;
    syncUiState();
    LOG_INFO(LogGame, "保留模式控件树已挂接(能力演示: 填充/可见性/旋转/预设/透明度/Z 序)");
    LOG_INFO(LogGame, "UI 根子节点数: {}", Tree->childCount());
}

void Game::syncUiState() {
    static constexpr char const* FillNames[] = {"stretch", "repeat", "center"};
    static constexpr char const* VisibilityNames[] = {"visible", "hidden", "collapsed"};
    static constexpr char const* PresetNames[] = {"center", "bottomRight", "topLeft"};
    if (StateText) {
        StateText->setText(std::string("填充 ") + FillNames[FillModeIndex] +
                           " · 面板 " + VisibilityNames[VisibilityIndex] +
                           " · 旋转 " + (RotateEnabled ? "on" : "off") +
                           " · 预设 " + PresetNames[BadgePresetIndex] +
                           " · 场景速度 " + std::to_string(SpinSpeed) + "x");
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
    syncUiState();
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
    syncUiState();
}

void Game::toggleRotate() {
    RotateEnabled = !RotateEnabled;
    syncUiState();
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
    syncUiState();
}

void Game::cycleOpacity() {
    OpacityIndex = (OpacityIndex + 1) % 3;
    static constexpr float Opacities[] = {1.0f, 0.35f, 0.7f};
    if (BadgeWidget) {
        BadgeWidget->setOpacity(Opacities[OpacityIndex]);
    }
    syncUiState();
}

void Game::updateUi(float DeltaSeconds) {
    if (!UiRootPtr || !BadgeWidget) {
        return;
    }
    // 旋转动画: 逐帧渲染变换(演示保留模式经失效链驱动动画; 每帧只失效徽标).
    if (RotateEnabled) {
        BadgeAngle += DeltaSeconds * 1.6f;
        BadgeWidget->setRenderTransform({{1.0f, 1.0f}, BadgeAngle, {0.0f, 0.0f}, {0.5f, 0.5f}});
    }
}


void Game::shutdownUi() noexcept {
    UiReady = false;
    UiTree.reset();
    UiRootPtr = nullptr;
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
        updateUi(DeltaSeconds);   // 保留模式 UI 状态推进(旋转动画等)

        // 提交: 保留模式(caelum→mirfak 平移后的列表) + 原控制窗口(立即模式)
        // 合并进同一张绘制列表 —— UiSub 为本帧游戏线程构建的拷贝, 可整体
        // move 进帧包(渲染线程独占消费; 不引用游戏线程持有的 caelum 列表)。
        mirfak::ui::UISubmission UiSub;
        if (RetainedList && UiReady) {
            mirfak::ui::UIDrawList Merged = *RetainedList;
            appendImmediateUi(Merged, Input);
            UiSub.DrawLists.push_back(std::move(Merged));
        } else {
            UiSub = buildUI(Input);
        }

        mirfak::scene::SceneSubmission Submission = mirfak::scene::SceneSubmission::fromScene(Scene);
        Submission.DebugLines = Debug;
        // W4: 非阻塞投递(帧包三槽轮转); 队列满/线程未运行返回 false 时丢帧
        // 且不打日志刷屏 —— 渲染线程滞后不得阻塞主线程事件泵/watchdog 心跳。
        if (!mirfak::RenderService::self().submitFrame(
                std::move(Submission), std::move(UiSub), FrameIndex++)) {
            // 丢帧(渲染线程滞后或关闭中): 刻意静默, 下一帧继续投递。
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
    } catch (std::exception const& E) {
        LOG_ERROR(LogGame, "tick 异常(单帧丢弃, 继续运行): {}", E.what());
    } catch (...) {
        LOG_ERROR(LogGame, "tick 未知异常(单帧丢弃, 继续运行)");
    }
}

// 把立即模式控制窗口追加到保留模式绘制列表尾部(同坐标空间; 顶点/索引平移).
void Game::appendImmediateUi(mirfak::ui::UIDrawList& Merged, GameInput const& Input) {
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
    Merged.Changed = true;   // 每帧都含控制窗口(交互态), 需重新上传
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
