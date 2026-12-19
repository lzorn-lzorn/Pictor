// scene_unlit.frag.hlsl — 场景无光照材质片元阶段: 顶点色 × (环境光 + N·L × 主光)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4   CameraPos;
    float4   LightDir;
    float4   LightColor;
    float4   Ambient;
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);

struct PSInput
{
    float4 Position : SV_Position;
    float3 Normal   : NORMAL0;
    float4 Color    : COLOR0;
};

float4 main(PSInput Input) : SV_Target
{
    float3 N = normalize(Input.Normal);
    float3 L = normalize(Frame.LightDir.xyz);
    float NoL = max(dot(N, L), 0.0);
    float3 Lighting = Frame.Ambient.rgb + NoL * Frame.LightColor.rgb * Frame.LightColor.w;
    return float4(Input.Color.rgb * Lighting, Input.Color.a);
}
