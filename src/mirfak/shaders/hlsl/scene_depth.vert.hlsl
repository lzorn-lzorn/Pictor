// scene_depth.vert.hlsl — 阴影贴图深度前级(#7 CSM: 每级联一个 pass, 视口 =
// 图集单元格, cascadeIndex 经 push 传入)。
// 输入: location0 = float3 位置(location1/2 与场景管线同布局, 未使用)。
// Set0/Binding3 = CSM UBO(4 级联 VP + 切片 + 图集参数;
//                 与 SceneShaderLayout.hpp 契约一致);
// Push = SceneObjectPush(模型矩阵, 80B) + uint cascadeIndex(offset 80)。
// 输出: 仅 SV_Position = 光空间裁剪坐标; 无片元阶段(D16 深度附件)。
// 深度比较: Less(管线), depth bias 经 vkCmdSetDepthBias(Constant=1.25, Slope=1.0)。

struct SceneCsm
{
    float4x4 ShadowViewProj[4];
    float4   CascadeSplits;   // xyz = 级联边界, w = near
    float4   AtlasParams;     // x = 级联数, y = 列数, z = 行数, w = 单元格纹素
};

[[vk::binding(3, 0)]] ConstantBuffer<SceneCsm> Csm : register(b3);

struct SceneObject
{
    float4x4 Model;
    float4   BaseColor;
};

struct ShadowPush
{
    SceneObject Object;
    uint        CascadeIndex;
};

[[vk::push_constant]] ShadowPush Push;

struct VSInput
{
    float3 Position : ATTRIBUTE0;
    float3 Normal   : ATTRIBUTE1;
    float4 Color    : ATTRIBUTE2;
    float2 UV       : ATTRIBUTE3;
};

float4 main(VSInput Input) : SV_Position
{
    uint Cascade = min(Push.CascadeIndex, 3u);
    float4 World = mul(Push.Object.Model, float4(Input.Position, 1.0));
    return mul(Csm.ShadowViewProj[Cascade], World);
}
