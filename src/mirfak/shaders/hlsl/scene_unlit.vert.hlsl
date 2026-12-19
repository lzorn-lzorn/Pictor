// scene_unlit.vert.hlsl — 场景无光照材质顶点阶段(内建着色器)。
// 输入: location0 = float3 位置, location1 = float3 法线, location2 = float4 颜色。
// Set0/Binding0 = 帧级 UBO(视图投影/相机/主光); Push = 模型矩阵 + 基色。

struct SceneFrame
{
    float4x4 ViewProj;
    float4   CameraPos;
    float4   LightDir;     // xyz = 方向(指向光), w 未用
    float4   LightColor;   // rgb = 光色(线性), w = 光强
    float4   Ambient;      // rgb = 环境光
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);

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

struct VSOutput
{
    float4 Position : SV_Position;
    float3 Normal   : NORMAL0;
    float4 Color    : COLOR0;
};

VSOutput main(VSInput Input)
{
    VSOutput Out;
    Out.Position = mul(Frame.ViewProj, mul(Object.Model, float4(Input.Position, 1.0)));
    Out.Normal   = mul((float3x3)Object.Model, Input.Normal);
    Out.Color    = Input.Color * Object.BaseColor;
    return Out;
}
