// sponza.vert.hlsl — Sponza 材质顶点阶段(自 assets/shaders/TextureVert.glsl 翻译)
//
// GLSL 原版 → HLSL 翻译映射:
//   layout(location=0) in vec3 inVert    → ATTRIBUTE0(位置)
//   layout(location=1) in vec3 inNormal  → ATTRIBUTE1(法线; 原版未使用, 翻译后
//                                          传给片元做光照)
//   layout(location=2) in vec2 inUV      → ATTRIBUTE3(UV; 引擎顶点布局
//                                          P3N3C4UV2 的 ATTRIBUTE2 为颜色,
//                                          原版无颜色槽, 恒白传入)
//   uniform mat4 MVP                     → 帧级 UBO Frame.ViewProj × 实例
//                                          Model(列主序; 引擎约定与
//                                          scene_unlit.vert 一致)
//   out vec2 vertUV                      → TEXCOORD0
// 绑定契约(与 scene_unlit.vert 相同, 布局兼容):
//   Set0/Binding0 = 帧级 UBO(ScenePerFrameUniforms)
//   Set1/Binding0 = 实例数据 SSBO(SceneInstanceData, 112B/实例)
// (灯光数组 UBO 仅片元阶段消费, 顶点阶段不声明 —— 布局子集合法。)

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4];
    float4x4 PrevViewProj;
    float4   JitterParams;
    float4   PadTail;
    float4   FogParams[2];
    float4   SsrParams;
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);

struct SceneInstanceData
{
    float4 Model0;          // 列 0
    float4 Model1;          // 列 1
    float4 Model2;          // 列 2
    float4 Model3;          // 列 3(含平移)
    float4 BaseColor;
    float4 CenterRadius;
    uint4  Misc;
};

[[vk::binding(0, 1)]] StructuredBuffer<SceneInstanceData> Instances : register(t0);

struct VSInput
{
    float3 Position : ATTRIBUTE0;
    float3 Normal   : ATTRIBUTE1;
    float4 Color    : ATTRIBUTE2;
    float2 UV       : ATTRIBUTE3;
};

struct VSOutput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float2 UV        : TEXCOORD0;
};

VSOutput main(VSInput Input, uint InstanceId : SV_InstanceID)
{
    VSOutput Out;
    SceneInstanceData Instance = Instances[InstanceId];
    float4 P = float4(Input.Position, 1.0);
    // 原版 gl_Position = MVP * vec4(inVert, 1): World = Model × P(列主序),
    // Clip = Frame.ViewProj × World。
    float4 World = Instance.Model0 * P.x + Instance.Model1 * P.y
                 + Instance.Model2 * P.z + Instance.Model3 * P.w;
    Out.Position = mul(Frame.ViewProj, World);
    // 法线变换(左上 3×3, 归一化; 与 scene_unlit.vert 同约定)。
    float3 N3 = Input.Normal;
    float3 TNormal = Instance.Model0.xyz * N3.x + Instance.Model1.xyz * N3.y
                   + Instance.Model2.xyz * N3.z;
    float TNormalLen = dot(TNormal, TNormal);
    Out.Normal = TNormalLen > 1e-8f ? TNormal * rsqrt(TNormalLen) : TNormal;
    Out.Color = Input.Color * Instance.BaseColor;
    Out.WorldPos = World.xyz;
    Out.UV = Input.UV;   // 原版 vertUV = inUV.st
    return Out;
}
