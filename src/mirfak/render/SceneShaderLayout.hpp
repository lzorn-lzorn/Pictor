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

/** @brief 帧级常量(set0/binding0): 256 字节。 */
struct ScenePerFrameUniforms
{
    std::array<float, 16> ViewProj{};     // 列主序
    std::array<float, 16> InvViewProj{};  // 列主序
    std::array<float, 4>  CameraPos{};    // w = 1
    std::array<float, 4>  ViewParams{};   // near, far, width, height
    std::array<float, 4>  FrameParams{};  // frameIndex, time, shadowEnabled(0/1), ShadowMapSize
    std::array<float, 4>  Ambient{};      // rgb, pad
    // ---- W6: 后处理数值级占位段(64B, 原 Pad 段重命名) ----
    // 4×float4 = 64B, 总大小 256B 不变。语义 M3 才填充(tonemap/SSAO/曝光等);
    // 本次由 SceneRenderGraph::writePerFrameUniforms 每帧写入
    // RenderSettings::PostProcess 快照。HLSL 侧同名成员 PostProcess[4]。
    std::array<std::array<float, 4>, 4> PostProcess{};
};
static_assert(sizeof(ScenePerFrameUniforms) == 256);

/** @brief 最大灯光数(灯光数组 UBO 容量; 点光/聚光由 B2 前向+聚类消费)。 */
inline constexpr uint32_t MaxSceneLights = 64;

/** @brief 单盏灯(set0/binding1 数组元素): 112 字节, std140。 */
struct SceneLightEntry
{
    std::array<float, 4>  ColorIntensity{};   // rgb × 强度, w = Range
    std::array<float, 4>  DirOrPos{};         // 方向光 = dir.xyz, 点光 = pos.xyz, w = Type(0 dir, 1 point)
    std::array<float, 4>  ConeParams{};       // inner, outer, sourceRadius, bias
    std::array<float, 16> ShadowViewProj{};   // 阴影光 VP(完整列主序; 禁用/无阴影时全零)
};
static_assert(sizeof(SceneLightEntry) == 112);

/** @brief 灯光数组 UBO(set0/binding1): 16 + 64×112 = 7184 字节。 */
struct SceneLightsUniforms
{
    uint32_t Count{0};
    uint32_t ShadowLightIndex{~0u};         // 产生阴影的方向光索引(无 = ~0)
    uint32_t Pad0{0}, Pad1{0};
    std::array<SceneLightEntry, MaxSceneLights> Lights{};
};
static_assert(sizeof(SceneLightsUniforms) == 7184);

/** @brief 每对象 push constant: 80 字节(不变)。 */
struct SceneObjectPush
{
    std::array<float, 16> Model{};        // 列主序
    std::array<float, 4>  BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(SceneObjectPush) == 80);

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

} // namespace pictor::mirfak::render
