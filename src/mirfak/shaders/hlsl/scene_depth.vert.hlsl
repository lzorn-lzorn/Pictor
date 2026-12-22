// scene_depth.vert.hlsl — 阴影贴图深度前级(1 级联方向光)。
// 输入: location0 = float3 位置(location1/2 与场景管线同布局, 未使用)。
// Set0/Binding1 = 灯光数组 UBO(取 ShadowLightIndex 对应的阴影光 VP,
//                 完整列主序 float4x4 —— 与 SceneShaderLayout.hpp 契约一致);
// Push = 模型矩阵(SceneObject 结构首部, 与场景管线 80B 布局兼容)。
// 输出: 仅 SV_Position = 光空间裁剪坐标; 无片元阶段(D16 深度附件)。
// 深度比较: Less(管线), depth bias 经 vkCmdSetDepthBias(Constant=1.25, Slope=1.0)。

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // xyz = dir/pos, w = Type(0 方向, 1 点)
    float4     ConeParams;         // inner, outer, sourceRadius, bias
    float4x4   ShadowViewProj;     // 阴影光 VP(完整列主序)
};

struct SceneLights
{
    uint    Count;
    uint    ShadowLightIndex;   // 无 = ~0
    uint    Pad0;
    uint    Pad1;
    SceneLightEntry Lights[64];
};

[[vk::binding(1, 0)]] ConstantBuffer<SceneLights> Lights : register(b1);

struct SceneObject
{
    float4x4 Model;
    float4   BaseColor;
};

[[vk::push_constant]] SceneObject Object;

struct VSInput
{
    float3 Position : ATTRIBUTE0;
    float3 Normal   : ATTRIBUTE1;
    float4 Color    : ATTRIBUTE2;
};

float4 main(VSInput Input) : SV_Position
{
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    float4 World = mul(Object.Model, float4(Input.Position, 1.0));
    return mul(Lights.Lights[ShadowIdx].ShadowViewProj, World);
}
