#pragma once
// ============================================================================
// SceneShaderLayout.hpp — 场景共享着色器的 C++/HLSL 布局契约
// ============================================================================
//
// 与 shaders/hlsl/scene_unlit.*.hlsl 一一对应; 任何改动必须同步两侧。
// 矩阵约定: C++ 侧存储列主序(第 i 列的 4 个分量连续), 与 HLSL float4x4 一致。
//
// 场景级共享 UBO(set0):
//   binding0  ScenePerFrameUniforms   256B(帧级常量; 尾部 PostProcess 段
//            64B = W6 后处理数值级占位, M3 填语义, 每帧写 RenderSettings::
//            PostProcess 快照)
//   binding1  SceneLightsUniforms     7184B(灯光数组, 16 + 64×112)
//   binding2  阴影图组合采样器(深度比较); 禁用阴影时绑定 1×1 D16 白图(值 1.0)
// 每对象 push constant(SceneObjectPush, 80B, Vertex)不变。
//
// 注: 阴影光 VP 存完整 16 分量列主序矩阵(方向光 ortho×view 的最后一列是
// 平移量, 不能省略; 第 4 行才是恒等 (0,0,0,1), 且 HLSL 的 M[i] 是行索引,
// "12 分量仿射"方案会丢平移并转置 —— 曾导致整地面误判为阴影)。

#include <infra/math/Matrix.hpp>

#include <array>
#include <cstdint>

namespace pictor::mirfak::render {

/** @brief 帧级常量(set0/binding0): 384 字节(#11 起含雾段)。 */
struct ScenePerFrameUniforms
{
    std::array<float, 16> ViewProj{};     // 列主序(已含 TAA 抖动偏移)
    std::array<float, 16> InvViewProj{};  // 列主序
    std::array<float, 4>  CameraPos{};    // w = 1
    std::array<float, 4>  ViewParams{};   // near, far, width, height
    std::array<float, 4>  FrameParams{};  // frameIndex, time, shadowEnabled(0/1), ShadowMapSize
    std::array<float, 4>  Ambient{};      // rgb, pad
    // ---- W6: 后处理数值级占位段(64B; M3 填语义) ----
    std::array<std::array<float, 4>, 4> PostProcess{};
    // ---- #10 TAA: 上一帧抖动后 VP(运动重投影)+ 抖动参数 ----
    // JitterParams: x/y = 本帧 NDC 抖动, z/w = 上帧 NDC 抖动(历史重投影)。
    std::array<float, 16> PrevViewProj{};
    std::array<float, 4>  JitterParams{};
    std::array<float, 4>  PadTail{};      // 对齐补齐(352B)
    // ---- #11 雾: FogParams[0] = {color.rgb, density}; [1] = {heightFalloff,
    //      heightStart, heightEnd, enabled} ----
    std::array<std::array<float, 4>, 2> FogParams{};
    // ---- #12 SSR: {步长, 步数, 强度, 细化步数} ----
    std::array<float, 4> SsrParams{0.5f, 32.0f, 0.6f, 6.0f};
};
static_assert(sizeof(ScenePerFrameUniforms) == 400);

/** @brief 最大灯光数(灯光数组 UBO 容量; 点光/聚光由 B2 前向+聚类消费)。 */
inline constexpr uint32_t MaxSceneLights = 64;

// 灯光类型编码(DirOrPos.w): 0 = 方向光, 1 = 点光, 2 = 聚光, 3 = 矩形光。
inline constexpr float SceneLightTypeDirectional = 0.0f;
inline constexpr float SceneLightTypePoint       = 1.0f;
inline constexpr float SceneLightTypeSpot        = 2.0f;
inline constexpr float SceneLightTypeRect        = 3.0f;

/** @brief 单盏灯(set0/binding1 数组元素): 144 字节, std140。 */
struct SceneLightEntry
{
    std::array<float, 4>  ColorIntensity{};   // rgb × 强度, w = Range
    std::array<float, 4>  DirOrPos{};         // 方向光 = dir.xyz, 点/聚/矩形 = pos.xyz, w = Type
    std::array<float, 4>  DirOrPos2{};        // 聚光 = 方向 xyz; 矩形 = 边向量 Lx xyz(w = 半宽)
    std::array<float, 4>  DirOrPos3{};        // 矩形 = 边向量 Ly xyz(w = 半高)
    std::array<float, 4>  ConeParams{};       // inner, outer, sourceRadius, bias
    std::array<float, 16> ShadowViewProj{};   // 阴影光 VP(完整列主序; 禁用/无阴影时全零)
};
static_assert(sizeof(SceneLightEntry) == 144);

/** @brief 灯光数组 UBO(set0/binding1): 16 + 64×144 = 9232 字节。 */
struct SceneLightsUniforms
{
    uint32_t Count{0};
    uint32_t ShadowLightIndex{~0u};         // 产生阴影的方向光索引(无 = ~0)
    uint32_t Pad0{0}, Pad1{0};
    std::array<SceneLightEntry, MaxSceneLights> Lights{};
};
static_assert(sizeof(SceneLightsUniforms) == 9232);

/** @brief 每对象 push constant: 80 字节(不变)。 */
struct SceneObjectPush
{
    std::array<float, 16> Model{};        // 列主序
    std::array<float, 4>  BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(SceneObjectPush) == 80);

// ============================================================================
// #7 CSM 级联阴影: set0/binding3 = CSM UBO(4 级联 VP + 切片 + 图集参数)
// ============================================================================
inline constexpr uint32_t SceneCsmUboBinding    = 3;
inline constexpr uint32_t MaxShadowCascades     = 4;
// #9 IBL: set0/binding4 = 环境立方图 CIS, binding5 = BRDF LUT CIS。
inline constexpr uint32_t SceneEnvBinding       = 4;
inline constexpr uint32_t SceneBrdfLutBinding   = 5;
// #13 反射探头: set0/binding6 = 探头数据 UBO, binding7 = 探头数组 CIS。
inline constexpr uint32_t SceneProbeUboBinding  = 6;
inline constexpr uint32_t SceneProbeArrayBinding = 7;
inline constexpr uint32_t MaxSceneProbes        = 4;
// 阴影管线 push constant: SceneObjectPush(80B) + uint32 cascadeIndex(offset 80)。
inline constexpr uint32_t ShadowPushCascadeOffset = sizeof(SceneObjectPush);

/** @brief CSM 级联阴影 UBO(set0/binding3): 4×64 + 16 + 16 = 288 字节。 */
struct SceneCsmUniforms
{
    std::array<std::array<float, 16>, MaxShadowCascades> ShadowViewProj{};  // 每级联列主序 VP
    std::array<float, 4>  CascadeSplits{};   // xyz = 级联 1..3 的视深边界, w = near
    // x = 级联数, y = 图集列数, z = 图集行数, w = 单元格纹素数。
    std::array<float, 4>  AtlasParams{1.0f, 1.0f, 1.0f, 1024.0f};
};
static_assert(sizeof(SceneCsmUniforms) == 288);

/** @brief 行主序 Mat4f → 列主序 16 分量存储。 */
inline void storeMat4ColumnMajor(infra::Mat4f const& M, std::array<float, 16>& Out) noexcept
{
    for (int Col = 0; Col < 4; ++Col) {
        for (int Row = 0; Row < 4; ++Row) {
            Out[Col * 4 + Row] = M[Row][Col];
        }
    }
}

// ============================================================================
// B2 增量: 实例 SSBO / per-mesh 常量 / indirect 参数 / 前向+聚类常量
// ============================================================================

/** @brief 单实例数据(实例 SSBO 元素, std430): 112 字节。 */
struct SceneInstanceData
{
    std::array<float, 16>    Model{};        // 列主序世界矩阵
    std::array<float, 4>     BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4>     CenterRadius{}; // xyz = 世界 AABB 中心, w = 包围球半径
    std::array<uint32_t, 4>  Misc{};         // x = mesh 注册表槽位, y = castShadow, z/w pad
};
static_assert(sizeof(SceneInstanceData) == 112);

/** @brief per-mesh 常量 SSBO 元素(MeshRegistry 按句柄槽位维护; 共享 VB/IB 池内偏移)。 */
struct SceneMeshConstants
{
    uint32_t IndexCount{0};     // 索引数(indexed=0 时无意义, cull 跳过)
    uint32_t FirstIndex{0};     // 共享索引池内首索引
    uint32_t VertexOffset{0};   // 共享顶点池内首顶点(indirect 的 vertexOffset 字段)
    uint32_t Indexed{0};        // 1 = 索引网格
};
static_assert(sizeof(SceneMeshConstants) == 16);

/** @brief VkDrawIndexedIndirectCommand 布局(5×u32, stride 20B)。 */
struct SceneDrawIndexedIndirectCommand
{
    uint32_t IndexCount{0};
    uint32_t InstanceCount{0};
    uint32_t FirstIndex{0};
    int32_t  VertexOffset{0};
    uint32_t FirstInstance{0};
};
static_assert(sizeof(SceneDrawIndexedIndirectCommand) == 20);

/** @brief cull compute push constant(16B): x = instanceCount。 */
struct CullComputePush
{
    uint32_t InstanceCount{0};
    uint32_t Pad0{0}, Pad1{0}, Pad2{0};
};
static_assert(sizeof(CullComputePush) == 16);

// 前向+聚类常量(与 cluster.comp.hlsl / scene_unlit.frag.hlsl 保持一致):
inline constexpr uint32_t ClusterTileSize            = 16;   // 屏幕 tile 边长(px)
inline constexpr uint32_t ClusterSliceCount          = 64;   // Z 对数切片数
inline constexpr uint32_t ClusterMaxLightsPerCluster = 32;   // 每 cluster 光列表容量

// ============================================================================
// H9 材质接线: 场景材质模型(set2 固定集合, 与 scene_unlit/scene_pbr 的
// Material UBO 契约一致)
// ============================================================================
// set2/binding0 = Material UBO(64B), binding1..3 = 组合图像采样器
// (Albedo/Normal/ORM 约定槽位; 无纹理时绑 1×1 默认图: 白/法线(0.5,0.5,1)/
// ORM(metallic=0, roughness=1))。材质参数名与 UBO 成员同名(模板按清单
// 校验), 打包偏移取 SPIR-V 反射真值。
inline constexpr uint32_t SceneMaterialSet          = 2;
inline constexpr uint32_t SceneMaterialUboBinding   = 0;
inline constexpr uint32_t SceneAlbedoBinding        = 1;
inline constexpr uint32_t SceneNormalBinding        = 2;
inline constexpr uint32_t SceneOrmBinding           = 3;
// 纹理开关位掩码(材质 UBO Params.x)。
inline constexpr uint32_t SceneTexFlagAlbedo        = 1u << 0;
inline constexpr uint32_t SceneTexFlagNormal        = 1u << 1;
inline constexpr uint32_t SceneTexFlagOrm           = 1u << 2;

/** @brief 场景材质模型 UBO(set2/binding0): 64 字节。 */
struct SceneMaterialUniforms
{
    std::array<float, 4> BaseColor{1.0f, 1.0f, 1.0f, 1.0f};      // rgb + a(线性能量)
    std::array<float, 4> MetallicRoughness{0.0f, 1.0f, 0.0f, 0.0f}; // x=metallic, y=roughness
    std::array<float, 4> Emissive{0.0f, 0.0f, 0.0f, 0.0f};       // rgb + 强度
    std::array<float, 4> Params{0.0f, 0.0f, 0.0f, 0.0f};         // x = 纹理开关位掩码
};
static_assert(sizeof(SceneMaterialUniforms) == 64);

/** @brief 反射探头数组 UBO(set0/binding6): 4 + 4×32 = 144 字节。 */
struct SceneProbeEntry
{
    std::array<float, 4> Pos{};               // xyz = 盒中心, w = 预留
    std::array<float, 4> HalfExtentLayer{};   // xyz = 半边长, w = 数组层基址(probeIndex×6)
};
static_assert(sizeof(SceneProbeEntry) == 32);

struct SceneProbesUniforms
{
    uint32_t Count{0};
    uint32_t Pad0{0}, Pad1{0}, Pad2{0};
    std::array<SceneProbeEntry, MaxSceneProbes> Probes{};
};
static_assert(sizeof(SceneProbesUniforms) == 144);

} // namespace pictor::mirfak::render
