//
// Game.cpp — 游戏模块实现: Sponza 场景 + 时间系统 + 天气 + 相机 + UI 状态机。
//
// 帧流程: Game::tick 更新游戏状态(相机 / 太阳 / 雨 / UI 同步)→ 投递
// mirfak::RenderService::submitFrame(场景交换包 + caelum 保留模式 UI,
// 非阻塞帧包; 录制在渲染线程)。UI 全部来自 JSON 描述文件
// (assets/ui/start_menu.json + assets/ui/hud_panel.json), 事件处理器经
// UIHandlerRegistry 按名字串接线。Game 不触碰 RHI。
//
// 分层: 资产导入经 infra::asset(引擎路径复用 AssetModule); 网格/材质/贴图
// 装配经 mirfak(importStaticScene); 太阳东升西落/天气/相机是游戏逻辑。

#include <game/Game.hpp>

#include <caelum/Root.hpp>
#include <caelum/StringId.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/UILoader.hpp>
#include <caelum/UITypes.hpp>
#include <caelum/UIWindowLoader.hpp>
#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/Checkbox.hpp>
#include <caelum/widgets/Slider.hpp>
#include <caelum/widgets/TextWidget.hpp>

#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
#include <engine/asset/AssetModule.hpp>
#include <engine/module/UISubsystem.hpp>   // UISubsystem 位于 engine 侧, 仅引擎路径可链接
#else
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/translators/MtlTranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>
#endif

#include <infra/asset/material/MtlData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/logger/Logger.hpp>
#include <infra/math/Color.hpp>
#include <infra/math/Vector.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/RenderService.hpp>
#include <mirfak/scene/ImportedScene.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/scene/Primitives.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

DECLARE_LOG_CATEGORY(LogGame, "#FFB74D");

namespace pictor {
namespace {

inline constexpr float Pi = 3.14159265358979323846f;
inline constexpr float TwoPi = Pi * 2.0f;

/** @brief 平滑阶跃(0..1 区间)。 */
[[nodiscard]] float smoothstep01(float Edge0, float Edge1, float X) noexcept
{
    float const T = std::clamp((X - Edge0) / (Edge1 - Edge0), 0.0f, 1.0f);
    return T * T * (3.0f - 2.0f * T);
}

[[nodiscard]] infra::LinearColor3D lerpColor(infra::LinearColor3D const& A,
                                             infra::LinearColor3D const& B, float T) noexcept
{
    return { A.r() + (B.r() - A.r()) * T,
             A.g() + (B.g() - A.g()) * T,
             A.b() + (B.b() - A.b()) * T };
}

[[nodiscard]] infra::Vec3f lerpVec(infra::Vec3f const& A, infra::Vec3f const& B, float T) noexcept
{
    return { A.x() + (B.x() - A.x()) * T,
             A.y() + (B.y() - A.y()) * T,
             A.z() + (B.z() - A.z()) * T };
}

/** @brief 资产路径候选(相对运行目录优先, 其次源码路径; 与 UI 加载同约定)。 */
[[nodiscard]] std::string findAssetPath(std::string_view Relative)
{
    static constexpr char const* Prefixes[] = {"", "../", "../../", "../../../"};
    for (char const* Prefix : Prefixes) {
        std::string Path = std::string(Prefix) + std::string(Relative);
        std::error_code Ec;
        if (std::filesystem::exists(Path, Ec) && !Ec) {
            return Path;
        }
    }
    return std::string(Relative);
}

// ---- Sponza 资产路径与参数 ----
inline constexpr std::string_view SponzaObjRelative = "assets/models/sponza.obj";
inline constexpr std::string_view SponzaMtlRelative = "assets/models/sponza.mtl";
inline constexpr std::string_view StartMenuJson = "assets/ui/start_menu.json";
inline constexpr std::string_view HudPanelJson = "assets/ui/hud_panel.json";
inline constexpr float SponzaScale = 0.01f;   // 3ds Max 单位(约 1100 世界单位)→ 米

} // namespace

// ============================ 生命周期 ======================================

bool Game::initialize()
{
    // 渲染服务由 RendererSubsystem 初始化(renderer 就绪后 gameplay 才启动,
    // 依赖图保证); 这里只经 RenderBackend 注册网格/贴图/材质资产。
    auto& Backend = mirfak::RenderService::self().backend();

    // ① Sponza: 资产管线导入(OBJ+MTL)→ mirfak 装配(网格 + 材质 + 贴图)。
    infra::asset::SceneData SceneIr;
    infra::asset::MtlData MtlIr;
    {
        std::string const ObjPath = findAssetPath(SponzaObjRelative);
        std::string const MtlPath = findAssetPath(SponzaMtlRelative);
#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
        auto ObjAsset = pictor::AssetModule::self().importAndRegister(ObjPath);
        auto MtlAsset = pictor::AssetModule::self().importAndRegister(MtlPath);
#else
        // 路径 B(无引擎): 就地组装 infra::asset 服务(与 AssetModule 同源)。
        infra::asset::TranslatorRegistry Translators;
        infra::asset::AssetCache Cache;
        infra::asset::AssetDatabase Database;
        infra::asset::ImportService Importer(infra::asset::ImportServiceConfig{
            &Translators, &Cache, &Database,
            infra::asset::PipelineConfig::defaults(), {}});
        Translators.add(std::make_unique<infra::asset::PasTranslator>());
        Translators.add(std::make_unique<infra::asset::ObjTranslator>());
        Translators.add(std::make_unique<infra::asset::MtlTranslator>());
        auto ImportOne = [&](std::string const& Path) {
            infra::asset::ImportRequest Request;
            Request.Source = infra::url::Url::fromFile(Path);
            return Importer.importFile(Request);
        };
        auto ObjAsset = ImportOne(ObjPath);
        auto MtlAsset = ImportOne(MtlPath);
#endif
        if (!ObjAsset || !MtlAsset) {
            LOG_ERROR(LogGame, "Sponza 资产导入失败: {}({})", ObjPath,
                      ObjAsset ? std::string() : std::string(ObjAsset.error().Message));
            shutdown();
            return false;
        }
        infra::asset::SceneData const* ScenePtr = ObjAsset->as<infra::asset::SceneData>();
        infra::asset::MtlData const* MtlPtr = MtlAsset->as<infra::asset::MtlData>();
        if (!ScenePtr || !MtlPtr) {
            LOG_ERROR(LogGame, "Sponza 资产解码失败(OBJ={} 对象 / MTL={} 材质)",
                      ScenePtr ? ScenePtr->Objects.size() : 0,
                      MtlPtr ? MtlPtr->Materials.size() : 0);
            shutdown();
            return false;
        }
        SceneIr = *ScenePtr;
        MtlIr = *MtlPtr;
        LOG_INFO(LogGame, "Sponza 资产导入: {} 对象 / {} 材质", SceneIr.Objects.size(),
                 MtlIr.Materials.size());
    }

    // ② mirfak 装配: 网格上传 + 材质实例(sponza 着色器)+ 贴图注册。
    mirfak::scene::ImportedSceneOptions Options;
    Options.RootTransform.Scale = {SponzaScale, SponzaScale, SponzaScale};
    // 贴图根目录: 跨工作目录健壮(与 OBJ/MTL 同一候选前缀解析);
    // MTL 相对路径 textures/... → <assets>/textures/...。
    Options.TextureBaseDir = findAssetPath("assets");
    Options.CastShadow = true;
    auto Assembled = mirfak::scene::importStaticScene(Backend, SceneIr, MtlIr, Options);
    if (!Assembled) {
        LOG_ERROR(LogGame, "Sponza 装配失败: {}", Assembled.error());
        shutdown();
        return false;
    }
    Scene.Meshes = std::move(Assembled->Components);
    for (std::string const& Warning : Assembled->Warnings) {
        LOG_WARNING(LogGame, "Sponza 装配告警: {}", Warning);
    }
    LOG_INFO(LogGame, "Sponza 装配完成: {} 网格实例", Scene.Meshes.size());

    // ③ 环境: 太阳(方向光)/相机/天空/雾/雨初始值。
    Scene.Lights.push_back(mirfak::scene::LightComponent{
        .Type = mirfak::scene::ELightType::Directional,
        .Color = {1.0f, 1.0f, 1.0f},
        .Intensity = 1.2f,
        .Range = 100.0f,
        .Direction = {0.0f, -1.0f, 0.0f},   // applyTimeOfDay 覆写
        .CastShadow = true,
        .Shadow = {.Resolution = 2048, .Bias = 0.002f, .Cascades = 4, .CascadeSplitLambda = 0.9f},
    });
    Scene.Camera.Position = CamPos;
    Scene.Camera.LookAt = CamPos + infra::Vec3f{0.0f, 0.0f, -1.0f};
    Scene.Camera.FovYRadians = 1.0472f;   // 60°
    Scene.Camera.Near = 0.05f;
    Scene.Camera.Far = 500.0f;
    Scene.Sky.Atmosphere = false;
    Scene.Fog.Enabled = true;
    Scene.Fog.HeightStart = 0.0f;
    Scene.Fog.HeightEnd = 40.0f;
    Scene.Rain = mirfak::scene::RainComponent{
        .Enabled = false,
        .Intensity = 0.5f,
        .FallSpeed = 9.0f,
        .WindX = 0.35f,
        .WindZ = 0.15f,
        .AreaCenter = {0.0f, 8.0f, 0.0f},
        .AreaHalfExtent = {19.0f, 13.0f, 12.0f},   // 覆盖整个 Sponza 庭院
        .MaxDrops = 32768,
        .Color = {0.72f, 0.82f, 0.98f, 0.85f},
    };
    applyTimeOfDay();
    applyRain();

    // ④ UI: 开始界面 + 控制面板(JSON 建树; 事件经 UIHandlerRegistry 接线)。
    loadUI();

    State = EGameState::MainMenu;
    Initialized = true;
    LOG_INFO(LogGame, "游戏就绪(Sponza / 时间系统 / 天气 / UI 状态机)");
    return true;
}

void Game::shutdown() noexcept
{
    shutdownUI();
    Scene = {};
    Debug.clear();
    Initialized = false;
}

// ============================ UI(JSON 驱动) ================================

std::unique_ptr<caelum::ui::Widget> Game::loadUiTree(char const* JsonPath,
                                                     std::string const& WindowTitle)
{
    std::string const Path = findAssetPath(JsonPath);
    auto Loaded = caelum::ui::UIWindowLoader::loadFile(Path);
    if (!Loaded) {
        LOG_ERROR(LogGame, "UI 资产加载失败: {}({})", Path, Loaded.error());
        return nullptr;
    }
    for (std::string const& W : Loaded->Warnings) {
        LOG_WARNING(LogGame, "UI 加载告警[{}]: {}", Path, W);
    }
#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
    // 窗口 schema 机制 → 平台窗口(title/size/...; A2)。仅引擎路径存在 UISubsystem。
    if (UISub && !WindowTitle.empty()) {
        caelum::ui::UIWindowSchema Schema = Loaded->Schema;
        Schema.Title = WindowTitle;
        UISub->applyWindowSchema(Schema);
    }
#endif
    return std::move(Loaded->Root);
}

void Game::loadUI()
{
    if (!UIRootPtr) {
        return;   // UI 尚未注入(UIModule 接线在 GameModule::onPostInitialize)
    }
    MenuTree = loadUiTree(StartMenuJson.data(), "Pictor · Sponza 庭院");
    HudTree = loadUiTree(HudPanelJson.data(), "");
    if (!MenuTree || !HudTree) {
        LOG_ERROR(LogGame, "UI 树加载失败(开始界面/控制面板缺一不可)");
        MenuTree.reset();
        HudTree.reset();
        return;
    }
    MenuRootWidget = MenuTree.get();
    HudRootWidget = HudTree.get();

    caelum::ui::CanvasSlot& MenuSlot = UIRootPtr->addChildToCanvas(std::move(MenuTree));
    MenuSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    MenuSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});
    caelum::ui::CanvasSlot& HudSlot = UIRootPtr->addChildToCanvas(std::move(HudTree));
    HudSlot.setAnchors({0.0f, 0.0f}, {1.0f, 1.0f});
    HudSlot.setOffsets({0.0f, 0.0f}, {0.0f, 0.0f});
    // 初始状态: 开始界面可见, 控制面板折叠。
    MenuRootWidget->setVisibility(caelum::ui::EVisibility::Visible);
    HudRootWidget->setVisibility(caelum::ui::EVisibility::Collapsed);

    // 控件引用(按 id 查找; 状态同步/展示用)。
    auto Find = [](caelum::ui::Widget* Root, char const* Id) -> caelum::ui::Widget* {
        return Root ? Root->findById(caelum::intern(Id)) : nullptr;
    };
    TimeSlider = dynamic_cast<caelum::ui::Slider*>(Find(HudRootWidget, "timeSlider"));
    RainSlider = dynamic_cast<caelum::ui::Slider*>(Find(HudRootWidget, "rainSlider"));
    SpeedSlider = dynamic_cast<caelum::ui::Slider*>(Find(HudRootWidget, "speedSlider"));
    RainToggle = dynamic_cast<caelum::ui::Checkbox*>(Find(HudRootWidget, "rainToggle"));
    AutoTimeToggle = dynamic_cast<caelum::ui::Checkbox*>(Find(HudRootWidget, "autoTimeToggle"));
    TimeLabel = dynamic_cast<caelum::ui::TextWidget*>(Find(HudRootWidget, "timeLabel"));
    FpsLabel = dynamic_cast<caelum::ui::TextWidget*>(Find(HudRootWidget, "fpsLabel"));

    registerHandlers();
    syncUiFromState();
    UIReady = true;
    // 控件查找自检: 缺失时说明 JSON 控件 id 与代码不一致(事件将静默失效)。
    LOG_INFO(LogGame, "UI 已挂接(开始界面 + 控制面板; JSON 驱动; 控件 {}",
             (TimeSlider && RainSlider && SpeedSlider && RainToggle && AutoTimeToggle
              && TimeLabel && FpsLabel)
                 ? "齐全"
                 : "缺失 —— 检查 hud_panel.json 控件 id");
}

void Game::shutdownUI() noexcept
{
    // 模块卸载前注销处理器(lambda 位于 libGame.so; 见旧版 SIGSEGV 修复说明)。
    auto& Handlers = caelum::ui::UIHandlerRegistry::instance();
    Handlers.unregisterWidgetHandler("OnEnterSponza");
    Handlers.unregisterWidgetHandler("OnBackToMenu");
    Handlers.unregisterWidgetHandler("OnTimeOfDayChange");
    Handlers.unregisterWidgetHandler("OnAutoTimeChange");
    Handlers.unregisterWidgetHandler("OnRainToggle");
    Handlers.unregisterWidgetHandler("OnRainIntensity");
    Handlers.unregisterWidgetHandler("OnCameraSpeed");
    UIReady = false;
    MenuTree.reset();
    HudTree.reset();
    MenuRootWidget = nullptr;
    HudRootWidget = nullptr;
    TimeSlider = nullptr;
    RainSlider = nullptr;
    SpeedSlider = nullptr;
    RainToggle = nullptr;
    AutoTimeToggle = nullptr;
    TimeLabel = nullptr;
    FpsLabel = nullptr;
    UIRootPtr = nullptr;
}

void Game::setUIRoot(caelum::ui::UIRoot* Root, mirfak::ui::UIDrawList* RetainedList,
                     UISubsystem* Ui) noexcept
{
    UIRootPtr = Root;
    this->RetainedList = RetainedList;
    UISub = Ui;
    if (UIRootPtr && Initialized) {
        loadUI();   // 注入发生在 initialize 之后时, 立即建树
    }
}

void Game::registerHandlers()
{
    using caelum::ui::UIHandlerRegistry;
    auto& Handlers = UIHandlerRegistry::instance();
    Handlers.registerWidgetHandler("OnEnterSponza", [this](caelum::ui::UIWidgetEvent const&) {
        enterMainScene();
        return true;
    });
    Handlers.registerWidgetHandler("OnBackToMenu", [this](caelum::ui::UIWidgetEvent const&) {
        backToMenu();
        return true;
    });
    Handlers.registerWidgetHandler("OnTimeOfDayChange", [this](caelum::ui::UIWidgetEvent const& Event) {
        if (SyncingUI) {
            return true;   // 状态 → UI 同步触发, 不回写
        }
        if (auto* Slider = dynamic_cast<caelum::ui::Slider*>(Event.Target)) {
            TimeOfDayHour = Slider->value();
            applyTimeOfDay();
        }
        return true;
    });
    Handlers.registerWidgetHandler("OnAutoTimeChange", [this](caelum::ui::UIWidgetEvent const& Event) {
        if (SyncingUI) {
            return true;
        }
        if (auto* Toggle = dynamic_cast<caelum::ui::Checkbox*>(Event.Target)) {
            TimeAutoAdvance = Toggle->isChecked();
        }
        return true;
    });
    Handlers.registerWidgetHandler("OnRainToggle", [this](caelum::ui::UIWidgetEvent const& Event) {
        if (SyncingUI) {
            return true;
        }
        if (auto* Toggle = dynamic_cast<caelum::ui::Checkbox*>(Event.Target)) {
            RainEnabled = Toggle->isChecked();
            applyRain();
        }
        return true;
    });
    Handlers.registerWidgetHandler("OnRainIntensity", [this](caelum::ui::UIWidgetEvent const& Event) {
        if (SyncingUI) {
            return true;
        }
        if (auto* Slider = dynamic_cast<caelum::ui::Slider*>(Event.Target)) {
            RainIntensity = Slider->value();
            applyRain();
        }
        return true;
    });
    Handlers.registerWidgetHandler("OnCameraSpeed", [this](caelum::ui::UIWidgetEvent const& Event) {
        if (SyncingUI) {
            return true;
        }
        if (auto* Slider = dynamic_cast<caelum::ui::Slider*>(Event.Target)) {
            CameraSpeed = Slider->value();
        }
        return true;
    });
}

void Game::enterMainScene()
{
    if (!UIReady || State == EGameState::InGame) {
        return;
    }
    State = EGameState::InGame;
    MenuRootWidget->setVisibility(caelum::ui::EVisibility::Collapsed);
    HudRootWidget->setVisibility(caelum::ui::EVisibility::Visible);
    syncUiFromState();
    LOG_INFO(LogGame, "进入主场景(相机控制已启用)");
}

void Game::backToMenu()
{
    if (!UIReady || State == EGameState::MainMenu) {
        return;
    }
    State = EGameState::MainMenu;
    HudRootWidget->setVisibility(caelum::ui::EVisibility::Collapsed);
    MenuRootWidget->setVisibility(caelum::ui::EVisibility::Visible);
    LOG_INFO(LogGame, "返回主菜单");
}

void Game::syncUiFromState()
{
    SyncingUI = true;
    if (TimeSlider) {
        TimeSlider->setValue(TimeOfDayHour);
    }
    if (RainSlider) {
        RainSlider->setValue(RainIntensity);
    }
    if (SpeedSlider) {
        SpeedSlider->setValue(CameraSpeed);
    }
    if (RainToggle) {
        RainToggle->setChecked(RainEnabled);
    }
    if (AutoTimeToggle) {
        AutoTimeToggle->setChecked(TimeAutoAdvance);
    }
    if (TimeLabel) {
        int const Hours = static_cast<int>(std::floor(TimeOfDayHour)) % 24;
        int const Minutes = static_cast<int>(std::floor((TimeOfDayHour - std::floor(TimeOfDayHour)) * 60.0f));
        char Buffer[16];
        std::snprintf(Buffer, sizeof(Buffer), "%02d:%02d", Hours, Minutes);
        TimeLabel->setText(Buffer);
    }
    SyncingUI = false;
}

// ============================ 时间系统(太阳东升西落) ========================

float Game::sunElevationRad() const noexcept
{
    // 6:00 日出, 12:00 天顶, 18:00 日落, 其余时间在地平线下(夜)。
    return std::sin(Pi * (TimeOfDayHour - 6.0f) / 12.0f);
}

float Game::sunAzimuthRad() const noexcept
{
    // 东(6:00, 0)→ 南向天顶(12:00, π/2)→ 西(18:00, π)。
    return Pi * (TimeOfDayHour - 6.0f) / 12.0f;
}

infra::Vec3f Game::sunDirection() const noexcept
{
    float const Elevation = sunElevationRad();
    float const Azimuth = sunAzimuthRad();
    float const CosEl = std::cos(Elevation);
    return { CosEl * std::cos(Azimuth), std::sin(Elevation), CosEl * std::sin(Azimuth) };
}

void Game::applyTimeOfDay()
{
    float const Elevation = sunElevationRad();
    float const DayFactor = smoothstep01(-0.15f, 0.35f, Elevation);
    float const SunHeight = std::clamp(Elevation, 0.0f, 1.0f);

    // 太阳(方向光): 低角度暖色 → 正午白; 夜间转冷色月光。
    infra::LinearColor3D const Warm{1.00f, 0.52f, 0.28f};
    infra::LinearColor3D const Noon{1.00f, 0.98f, 0.92f};
    infra::LinearColor3D const Moon{0.30f, 0.40f, 0.62f};
    infra::LinearColor3D const DaySun = lerpColor(Warm, Noon, std::sqrt(SunHeight));
    infra::LinearColor3D const SunColor = lerpColor(Moon, DaySun, DayFactor);
    float const Intensity = 0.06f + 1.5f * DayFactor;

    // 环境光/天空/雾: 昼夜插值。
    infra::LinearColor3D const NightAmbient{0.045f, 0.055f, 0.10f};
    infra::LinearColor3D const DayAmbient{0.60f, 0.62f, 0.68f};
    infra::LinearColor3D const NightSky{0.012f, 0.016f, 0.035f};
    infra::LinearColor3D const DaySky{0.30f, 0.52f, 0.82f};
    // 黄昏天空暖色分量(太阳贴地平线时)。
    float const DuskWarmth = smoothstep01(0.0f, 0.12f, SunHeight) * (1.0f - DayFactor * 0.6f);

    Scene.Ambient = lerpColor(NightAmbient, DayAmbient, DayFactor);
    Scene.Sky.FallbackColor = lerpColor(NightSky, DaySky, DayFactor);
    Scene.Sky.FallbackColor = {
        Scene.Sky.FallbackColor.r() + 0.22f * DuskWarmth,
        Scene.Sky.FallbackColor.g() + 0.07f * DuskWarmth,
        Scene.Sky.FallbackColor.b() - 0.05f * DuskWarmth,
    };
    Scene.Fog.Color = lerpColor(NightSky * 1.4f, DaySky * 0.9f, DayFactor);
    Scene.Fog.Density = 0.012f + 0.006f * (1.0f - DayFactor);   // 夜雾稍浓

    if (!Scene.Lights.empty()) {
        Scene.Lights[0].Color = SunColor;
        Scene.Lights[0].Intensity = Intensity;
        Scene.Lights[0].Direction = sunDirection();
    }
    if (TimeLabel) {
        int const Hours = static_cast<int>(std::floor(TimeOfDayHour)) % 24;
        int const Minutes = static_cast<int>(std::floor((TimeOfDayHour - std::floor(TimeOfDayHour)) * 60.0f));
        char Buffer[16];
        std::snprintf(Buffer, sizeof(Buffer), "%02d:%02d", Hours, Minutes);
        TimeLabel->setText(Buffer);
    }
}

void Game::applyRain()
{
    Scene.Rain.Enabled = RainEnabled;
    Scene.Rain.Intensity = RainIntensity;
}

// ============================ 每帧逻辑 ======================================

void Game::updateCamera(float DeltaSeconds, GameInput const& Input)
{
    // 右键按住 → 鼠标相对位移旋转视角。
    if (Input.RightHeld) {
        Yaw -= Input.RelX * 0.0045f;
        Pitch -= Input.RelY * 0.0045f;
        Pitch = std::clamp(Pitch, -1.45f, 1.45f);
    }

    // 移动(WASD + QE; Shift 加速)。
    bool const Fast = infra::hasKey(Input.HeldKeys, infra::EKey::ShiftLeft)
                   || infra::hasKey(Input.HeldKeys, infra::EKey::ShiftRight);
    float const Speed = CameraSpeed * (Fast ? 3.0f : 1.0f);
    float const CosPitch = std::cos(Pitch);
    infra::Vec3f const Forward{std::sin(Yaw) * CosPitch, std::sin(Pitch), -std::cos(Yaw) * CosPitch};
    infra::Vec3f const Right{std::cos(Yaw), 0.0f, std::sin(Yaw)};

    infra::Vec3f Move{0.0f, 0.0f, 0.0f};
    if (infra::hasKey(Input.HeldKeys, infra::EKey::W)) Move += Forward;
    if (infra::hasKey(Input.HeldKeys, infra::EKey::S)) Move -= Forward;
    if (infra::hasKey(Input.HeldKeys, infra::EKey::D)) Move += Right;
    if (infra::hasKey(Input.HeldKeys, infra::EKey::A)) Move -= Right;
    if (infra::hasKey(Input.HeldKeys, infra::EKey::E)) Move.y() += 1.0f;
    if (infra::hasKey(Input.HeldKeys, infra::EKey::Q)) Move.y() -= 1.0f;
    float const MoveLen = Move.length();
    if (MoveLen > 1e-5f) {
        CamPos += Move / MoveLen * (Speed * DeltaSeconds);
    }

    // 相机写入场景(渲染线程经 SceneSubmission 消费)。
    Scene.Camera.Position = CamPos;
    Scene.Camera.LookAt = CamPos + Forward;
}

void Game::updateTimeOfDay(float DeltaSeconds)
{
    if (!TimeAutoAdvance) {
        return;
    }
    TimeOfDayHour = std::fmod(TimeOfDayHour + TimeSpeed * DeltaSeconds, 24.0f);
    applyTimeOfDay();
}

void Game::update(float DeltaSeconds, GameInput const& Input)
{
    switch (State) {
        case EGameState::MainMenu:
            // 开始界面: 静态取景(时间停在 9:00), 无相机控制。
            break;
        case EGameState::InGame:
            updateCamera(DeltaSeconds, Input);
            updateTimeOfDay(DeltaSeconds);
            break;
        case EGameState::Boot:
        default:
            break;
    }
}

// ============================ 帧循环 ========================================

void Game::tick(float DeltaSeconds, GameInput const& Input)
{
    if (!Initialized) {
        return;
    }
    try {
        ElapsedSeconds += static_cast<double>(DeltaSeconds);
        update(DeltaSeconds, Input);

        // 提交: caelum 保留模式列表(UIModule 每帧驱动重建)拷贝进帧包;
        // 帧包环满时跳过构建与投递(深拷贝被拒后本地析构造成秒级停顿)。
        if (mirfak::RenderService::self().hasFrameCapacity()) {
            mirfak::ui::UISubmission UISub;
            if (RetainedList && UIReady) {
                UISub.DrawLists.push_back(*RetainedList);
            }
            mirfak::scene::SceneSubmission Submission =
                mirfak::scene::SceneSubmission::fromScene(Scene, Debug);
            // W4: 非阻塞投递(帧包三槽轮转); 帧时钟通道传累计时间 + 帧时长
            // (帧级 UBO FrameParams.y 与雨滴模拟的时间源)。
            if (!mirfak::RenderService::self().submitFrame(
                    std::move(Submission), std::move(UISub), FrameIndex++,
                    static_cast<float>(ElapsedSeconds), DeltaSeconds)) {
                // 丢帧(容量刚被抢占): 刻意静默, 下一帧继续投递。
            }
        }
        // 最近完成帧状态(渲染线程异步回传): DeviceLost 语义保留。
        switch (mirfak::RenderService::self().lastFrameStatus()) {
            case mirfak::EFrameStatus::DeviceLost:
                LOG_ERROR(LogGame, "设备丢失, 渲染中止(需整体重建)");
                break;
            case mirfak::EFrameStatus::Rendered:
            case mirfak::EFrameStatus::Skipped:
            case mirfak::EFrameStatus::SwapchainOutOfDate:
                break;
        }

        // FPS 统计(每秒滑动窗口): 诊断日志 + 界面显示。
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
