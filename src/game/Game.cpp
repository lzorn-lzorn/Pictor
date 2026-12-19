//
// Game.cpp — 游戏模块实现: 场景数据提供者 + 演示逻辑。
//
// 帧流程: Game::tick 更新场景(立方体自旋 + 卫星环绕)→ 构建 UI(立即模式,
// 输入驱动)→ 提交 mirfak::RenderService::renderFrame(场景交换包 + UI)。
// 全部渲染执行(RDG 构图/录制/提交)在渲染服务内完成, Game 不触碰 RHI。
//

#include <game/Game.hpp>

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

    Initialized = true;
    LOG_INFO(LogGame, "游戏场景就绪(mirfak: 3 网格 / 主光 / 相机 / 调试线 / UI)");
    return true;
}

void Game::shutdown() noexcept {
    // 场景数据归零; 网格/材质等 GPU 资产由渲染服务持有, 随 RendererSubsystem
    // 的逆拓扑关闭释放(本子系统先于 renderer 关闭, 依赖图保证)。
    CubeMesh = {};
    SphereMesh = {};
    PlaneMesh = {};
    Scene = {};
    Debug.clear();
    Initialized = false;
}

// ============================ 帧循环 ========================================

void Game::tick(float DeltaSeconds, GameInput const& Input) {
    if (!Initialized) {
        return;
    }

    update(DeltaSeconds);

    mirfak::ui::UISubmission const UiSub = buildUI(Input);

    mirfak::scene::SceneSubmission Submission = mirfak::scene::SceneSubmission::fromScene(Scene);
    Submission.DebugLines = Debug;
    auto const Status = mirfak::RenderService::self().renderFrame(
        std::move(Submission), &UiSub, FrameIndex++);
    switch (Status) {
        case mirfak::EFrameStatus::DeviceLost:
            LOG_ERROR(LogGame, "设备丢失, 渲染中止(需整体重建)");
            break;
        case mirfak::EFrameStatus::Rendered:
        case mirfak::EFrameStatus::Skipped:
        case mirfak::EFrameStatus::SwapchainOutOfDate:
            break;
    }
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

mirfak::ui::UISubmission Game::buildUI(GameInput const& Input) {
    // 逻辑尺寸 = 交换链像素尺寸(窗口未设高 DPI, DPI=1 约定)
    UI.Begin(
        static_cast<float>(rhi::RhiSystem::self().swapchainWidth()),
        static_cast<float>(rhi::RhiSystem::self().swapchainHeight()),
        mirfak::ui::ImmediateContext::Input{
            Input.MouseX, Input.MouseY, Input.LeftPressed, Input.LeftHeld });
    {
        bool Open = true;
        if (UI.BeginWindow("Mirfak", { 24.0f, 24.0f, 280.0f, 200.0f }, &Open)) {
            UI.Slider({ 12.0f, 40.0f, 256.0f, 24.0f }, &SpinSpeed, 0.0f, 4.0f);
            UI.ProgressBar({ 12.0f, 78.0f, 256.0f, 14.0f },
                           std::fmod(SpinAngle, 6.2832f) / 6.2832f);
            UI.SeparatorH(108.0f, 256.0f);
            if (UI.Button({ 12.0f, 122.0f, 90.0f, 26.0f })) {
                SpinAngle = 0.0f;      // 点击复位旋转
            }
            UI.DrawRect({ 118.0f, 122.0f, 26.0f, 26.0f },
                        { 0.85f, 0.45f, 0.25f, 1.0f }, 4.0f);   // 立方体基色色块
        }
        UI.EndWindow();
    }
    UI.End();

    mirfak::ui::UISubmission Sub;
    Sub.DrawLists.push_back(UI.DrawList());
    return Sub;
}

} // namespace pictor
