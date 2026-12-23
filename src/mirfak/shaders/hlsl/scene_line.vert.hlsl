// scene_line.vert.hlsl — 调试线顶点阶段(B2: 自旧 scene_unlit.vert 照搬)。
// 调试线无实例 SSBO/聚类: 继续 push Model/BaseColor(与 B1 契约一致)。
// 输入: location0 = float3 位置, location1 = float3 法线, location2 = float4 颜色。
// Set0/Binding0 = 帧级 UBO(视图投影/相机/环境, 256B);
// Set0/Binding1 = 灯光数组 UBO(7184B, 阴影光 VP 取 Lights[ShadowLightIndex],
//                 完整列主序 float4x4 —— 与 SceneShaderLayout.hpp 契约一致);
// Push = 模型矩阵 + 基色(80B)。
// 输出: Normal(顶点色直通)、WorldPos(TEXCOORD1)、LightClip(阴影光裁剪空间, TEXCOORD2)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4]; // 后处理数值段(64B, W6 占位; M3 填语义); 192B → 256B
    float4x4 PrevViewProj;   // #10 TAA: 上一帧抖动后 VP
    float4   JitterParams;   // xy = 本帧 NDC 抖动, zw = 上帧
    float4   PadTail;
    float4   FogParams[2];  // #11 雾: [0]={color,density}, [1]={heightFalloff,start,end,enabled}
    float4   SsrParams;      // #12 SSR: {步长, 步数, 强度, 细化步数}
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // xyz = dir/pos, w = Type(0 方向, 1 点)
    float4     DirOrPos2;          // 聚光方向 / 矩形边 Lx
    float4     DirOrPos3;          // 矩形边 Ly
    float4     ConeParams;         // inner, outer, sourceRadius, bias
    float4x4   ShadowViewProj;     // 阴影光 VP(完整列主序; 禁用时全零)
};

struct SceneLights
{
    uint    Count;
    uint    ShadowLightIndex;   // 无 = ~0
    uint    Pad0;
    uint    Pad1;
    SceneLightEntry Lights[64];
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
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
    float2 UV       : ATTRIBUTE3;   // v2 布局(调试线恒 0; 未消费但声明以对齐管线输入)
};

struct VSOutput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float4 LightClip : TEXCOORD2;
};

VSOutput main(VSInput Input)
{
    VSOutput Out;
    float4 World = mul(Object.Model, float4(Input.Position, 1.0));
    Out.Position  = mul(Frame.ViewProj, World);
    Out.Normal    = mul((float3x3)Object.Model, Input.Normal);
    Out.Color     = Input.Color * Object.BaseColor;
    Out.WorldPos  = World.xyz;
    // 阴影禁用时 ShadowLightIndex = ~0 → 钳到 63(全零条目 → LightClip = 0,
    // 片元阶段由 FrameParams.z 门控, 不会被采样)。
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    Out.LightClip = mul(Lights.Lights[ShadowIdx].ShadowViewProj, World);
    return Out;
}
