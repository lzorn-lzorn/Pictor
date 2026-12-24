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
#include <mirfak/material/Material.hpp>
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
    std::array<float, 4> BaseColor{1.0f, 1.0f, 1.0f, 1.0f};   // 顶点色调制(材质参数另有 BaseColor)
    // H9 材质接线: 可选材质实例(无效 = 无材质, 走默认材质/GPU 剔除间接路径;
    // 有效 = 几何 pass 按材质分组 CPU 直绘, 跳过 GPU 剔除)。
    material::MaterialInstanceHandle Material{};
    // 相机掩码(评审修复 M3: 原 uint32_t{0xFFFF} 与命令流槽位/载荷的 uint8_t
    // 不一致; 统一为 uint8_t{0xFF}。v1 快照路径的 SceneRenderGraph 未拷贝
    // 该字段到 GPU 数据(grep 确认), 宽度收紧无消费方影响)。
    uint8_t VisibilityMask{0xFF};
    bool CastShadow{true};
    bool Transparent{false};    // 半透明(透明 pass 渲染: 深度只读, 后→前)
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

/**
 * @brief 降雨组件(描述 + 渲染参数; 模拟与绘制由渲染线程的 RainPass 承担)。
 *        游戏/逻辑线程每帧写入参数(随 SceneSubmission 传递), 渲染线程按
 *        DeltaSeconds 推进液滴并实例化绘制(见 render/SceneRenderGraph.cpp)。
 */
struct RainComponent
{
    bool Enabled{false};
    float Intensity{1.0f};               // 0..1(液滴数量 = MaxDrops × Intensity)
    float FallSpeed{9.0f};               // 下落速度, 米/秒
    float WindX{0.0f};                   // 水平风, 米/秒(世界 +X)
    float WindZ{0.0f};                   // 水平风, 米/秒(世界 +Z)
    infra::Vec3f AreaCenter{0.0f, 9.0f, 0.0f};     // 降雨区域中心(世界)
    infra::Vec3f AreaHalfExtent{16.0f, 10.0f, 16.0f};  // 区域半边长(世界)
    uint32_t MaxDrops{8192};             // 液滴预算(实际 = MaxDrops × Intensity)
    infra::LinearColor4D Color{0.55f, 0.68f, 0.85f, 0.5f};  // 雨色(rgb + alpha)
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
    RainComponent Rain;
    // 全局环境光(线性 RGB; 帧级 UBO Frame.Ambient 来源 —— 时间系统驱动
    // 昼夜环境亮度; 缺省与旧硬编码一致)。
    infra::LinearColor3D Ambient{0.15f, 0.15f, 0.18f};
};

/**
 * @brief 场景视图请求(3DView / SceneCapture 捕获子图; 设计报告 §6.3)。
 *        与主相机解耦: 捕获子图用自己的相机/尺寸渲到离屏 RT, 由 UI
 *        Viewport 元素采样或读回/反射消费; CaptureDepth 为递归捕获
 *        (镜中镜)深度上限防护。
 */
struct SceneViewRequest
{
    CameraComponent Camera;
    uint32_t Width{0}, Height{0};
    uint32_t CaptureDepth{0};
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
    RainComponent Rain;
    infra::LinearColor3D Ambient{0.15f, 0.15f, 0.18f};   // 全局环境光(帧级 UBO 来源)
    DebugDrawList DebugLines;              // 调试绘制(场景数据的一部分)
    uint64_t Version{0};

    /**
     * @brief 整拷贝(编辑器/离线路径); 调试线段不再被丢弃(评审修复 L7)。
     * @param Scene 场景描述
     * @param DebugLines 调试绘制(值传入, move 进帧包; 默认空列表, 调用方可省略)
     */
    static SceneSubmission fromScene(Scene const& Scene, DebugDrawList DebugLines = {});
};

} // namespace pictor::mirfak::scene
