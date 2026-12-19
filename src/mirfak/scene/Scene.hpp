#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// Scene.hpp — 场景描述(组件模型)
// ============================================================================
//
// Scene 是描述层: 可编辑、可序列化(后续接 infra::serde)的组件集合。
// 渲染侧经 SceneSubmission(帧交换包)把组件投影到 RenderScene(见 RenderScene.hpp)。
//
// v1 组件集: 网格 / 光源 / 相机 / 粒子 / 大气 / 雾 / 天空 / 贴花 / 反射探头
// (粒子/大气/探头为描述 + 渲染挂点, 渲染实现随里程碑推进)。

#include <infra/math/Color.hpp>
#include <infra/math/Transform.hpp>
#include <infra/math/Vector.hpp>
#include <infra/functions/GId.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <mirfak/scene/DebugDraw.hpp>

namespace pictor::mirfak::scene {

struct MeshTag {};
using MeshHandle = infra::Handle<MeshTag>;

// ============================================================================
// 资产与组件
// ============================================================================

struct MeshComponent
{
    MeshHandle Mesh;
    infra::Transform LocalToWorld;
    std::array<float, 4> BaseColor{1.0f, 1.0f, 1.0f, 1.0f};   // v1: 组件直带基色
    uint32_t VisibilityMask{0xFFFF};
    bool CastShadow{true};
};

enum class ELightType : uint8_t { Directional, Point, Spot, Rect };

struct ShadowDesc
{
    uint32_t Resolution{1024};
    float Bias{0.005f};
    uint32_t Cascades{4};
    float CascadeSplitLambda{0.9f};
};

struct LightComponent
{
    ELightType Type{ELightType::Directional};
    infra::LinearColor3D Color{1.0f};       // 线性 RGB(光度学强度在 Intensity)
    float Intensity{3.0f};
    float Range{100.0f};                    // Point/Spot/Rect
    float InnerCone{0.8f}, OuterCone{0.9f}; // Spot 锥角(cos)
    infra::Vec3f Position{};
    infra::Vec3f Direction{0.0f, -1.0f, 0.0f};
    float SourceRadius{0.05f};              // 面积光/软阴影
    bool CastShadow{false};
    ShadowDesc Shadow;
};

struct CameraComponent
{
    infra::Vec3f Position{0.0f, 1.5f, 5.0f};
    infra::Vec3f LookAt{0.0f, 0.5f, 0.0f};
    float FovYRadians{1.0472f};             // 60°
    float Near{0.1f}, Far{1000.0f};
    bool Orthographic{false};
    float OrthoSize{5.0f};

    [[nodiscard]] infra::Mat4f view() const noexcept;
    [[nodiscard]] infra::Mat4f proj(float Aspect) const noexcept;   // 含 Y 翻转(Vulkan NDC)
    [[nodiscard]] infra::Mat4f viewProj(float Aspect) const noexcept;
};

/** @brief 粒子系统(描述; GPU 模拟渲染为后续里程碑)。 */
struct ParticleSystemComponent
{
    uint32_t Capacity{1024};
    float SpawnRate{100.0f};
    float LifeMin{1.0f}, LifeMax{2.0f};
    infra::Vec3f Position{};
    infra::Vec3f Velocity{0.0f, 1.0f, 0.0f};
    float SizeMin{0.02f}, SizeMax{0.08f};
    infra::LinearColor4D Color{1.0f, 0.6f, 0.2f, 1.0f};
    bool CastShadow{false};
};

/** @brief 大气参数(Bruneton 物理量; 预计算 LUT 渲染为后续里程碑)。 */
struct AtmosphereComponent
{
    bool Enabled{false};
    infra::LinearColor3D RayleighScatter{5.802e-6f, 13.558e-6f, 33.1e-6f};
    infra::LinearColor3D MieScatter{3.996e-6f};
    float RayleighScaleHeight{8000.0f};
    float MieScaleHeight{1200.0f};
    float MieAnisotropy{0.8f};
    float GroundAlbedo{0.3f};
    infra::Vec3f SunDirection{0.0f, 1.0f, 0.0f};
    infra::LinearColor3D SunIlluminance{20.0f};
};

struct FogComponent
{
    bool Enabled{false};
    infra::LinearColor3D Color{0.7f};
    float Density{0.001f};
    float HeightFalloff{0.0f};
    float HeightStart{0.0f}, HeightEnd{100.0f};
};

struct SkyComponent
{
    bool Atmosphere{true};
    infra::LinearColor3D FallbackColor{0.15f, 0.3f, 0.6f};   // 无大气时的清屏色
};

struct DecalComponent
{
    infra::Transform LocalToWorld;
    std::array<float, 2> HalfExtent{0.5f, 0.5f};
    uint32_t Order{0};
};

struct ReflectionProbeComponent
{
    infra::Vec3f Position{};
    std::array<float, 3> HalfExtent{5.0f, 5.0f, 5.0f};
    uint32_t Resolution{128};
    bool ParallaxCorrected{true};
};

// ============================================================================
// Scene 与帧交换包
// ============================================================================

struct Scene
{
    infra::GId Id{infra::GId::makeGuid()};
    std::vector<MeshComponent> Meshes;
    std::vector<LightComponent> Lights;
    CameraComponent Camera;
    std::vector<ParticleSystemComponent> Particles;
    AtmosphereComponent Atmosphere;
    FogComponent Fog;
    SkyComponent Sky;
    std::vector<DecalComponent> Decals;
    std::vector<ReflectionProbeComponent> Probes;
};

/** @brief 帧交换包: 游戏线程填充, 渲染线程消费(move 语义)。 */
struct PICTOR_CORE_API SceneSubmission
{
    std::vector<MeshComponent> Meshes;
    std::vector<LightComponent> Lights;
    CameraComponent Camera;
    std::vector<ParticleSystemComponent> Particles;
    AtmosphereComponent Atmosphere;
    FogComponent Fog;
    SkyComponent Sky;
    std::vector<DecalComponent> Decals;
    std::vector<ReflectionProbeComponent> Probes;
    DebugDrawList DebugLines;              // 调试绘制(场景数据的一部分)
    uint64_t Version{0};

    static SceneSubmission fromScene(Scene const& Scene);   // 整拷贝(编辑器/离线路径)
};

} // namespace pictor::mirfak::scene
