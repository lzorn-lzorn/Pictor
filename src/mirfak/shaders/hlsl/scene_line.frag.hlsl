// scene_line.frag.hlsl — 调试线片元阶段(B2: 自旧 scene_unlit.frag 照搬)。
// 调试线无 SSBO/聚类: 光照 = 环境光 + Σ 方向光 N·L + 主方向光 PCF 3×3 阴影。
// Set0/Binding2 = 阴影图组合采样器(深度比较, 同 set/binding 的 Texture2D +
// SamplerComparisonState 由 DXC 合并为 combined image sampler);
// 阴影禁用时绑定 1×1 D16 白图(值 1.0 → 全不阴影), UV 出 [0,1] 亦返回不阴影。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4]; // 后处理数值段(64B, W6 占位; M3 填语义); 192B → 256B
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // xyz = dir/pos, w = Type(0 方向, 1 点)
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
[[vk::binding(2, 0)]] Texture2D ShadowMap : register(t2);
[[vk::binding(2, 0)]] SamplerComparisonState ShadowSampler : register(s2);

struct PSInput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float4 LightClip : TEXCOORD2;
};

// PCF 3×3 深度比较阴影因子: 1.0 = 全亮, 0.0 = 全暗。
float SamplePcf3x3(float4 LightClip, float Bias)
{
    float3 Ndc = LightClip.xyz / LightClip.w;
    // 修复 H8: Vulkan 正向视口下 NDC y=-1 → y_f=0 → 帧缓冲顶行(v=0),
    // y=+1 → 底行(v=1)。阴影 pass 按正向视口光栅化(CPU ortho 无 Y 翻转),
    // 光空间 +Y 写入底行 —— 采样 v 与 NDC y 同向, 直接取 +, 不再翻转
    // (旧 0.5 - Ndc.y*0.5 垂直镜像, 阴影错位)。
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 + Ndc.y * 0.5);
    if (Uv.x < 0.0 || Uv.x > 1.0 || Uv.y < 0.0 || Uv.y > 1.0)
    {
        return 1.0;   // UV 出 [0,1] → 不阴影(与采样器 border white 双保险)
    }
    float MapSize = max(Frame.FrameParams.w, 1.0);
    float2 Texel = 1.0 / MapSize;
    float Ref = Ndc.z - Bias;
    float Sum = 0.0;
    [unroll]
    for (int Y = -1; Y <= 1; ++Y)
    {
        [unroll]
        for (int X = -1; X <= 1; ++X)
        {
            Sum += ShadowMap.SampleCmpLevelZero(ShadowSampler, Uv + float2(X, Y) * Texel, Ref);
        }
    }
    return Sum / 9.0;
}

float4 main(PSInput Input) : SV_Target
{
    // 零法线(调试线约定)→ 确定性退化为无光照(仅环境光):
    // normalize(0) 为未定义行为, 其 NaN 在不同优化路径下表现不一
    // (曾导致调试线在有无阴影代码时亮度不一致)。
    float NLen = dot(Input.Normal, Input.Normal);
    float3 N = NLen > 1e-8f ? Input.Normal * rsqrt(NLen) : float3(0.0, 0.0, 0.0);
    float3 Lighting = Frame.Ambient.rgb;

    // 阴影: 仅在启用时采样; 主方向光 = ShadowLightIndex(构建期已保证 < Count)。
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    float Shadow = 1.0;
    if (Frame.FrameParams.z > 0.5)
    {
        Shadow = SamplePcf3x3(Input.LightClip, Lights.Lights[ShadowIdx].ConeParams.w);
    }

    if (Lights.Count == 0)
    {
        // 无灯光: 保持 v1 默认主光近似。
        float3 L = normalize(float3(0.3, 1.0, 0.2));
        Lighting += max(dot(N, L), 0.0) * 0.6;
    }
    else
    {
        [loop]
        for (uint I = 0; I < Lights.Count; ++I)
        {
            SceneLightEntry Entry = Lights.Lights[I];
            if (Entry.DirOrPos.w > 0.5)
            {
                continue;   // 点/聚光不进调试线光照(v1)
            }
            float3 DirVec = Entry.DirOrPos.xyz;
            // 修复 L5: normalize(0) 未定义(NaN 会污染整个光照项) —— 零/退化
            // 方向退回固定下方向(与 v1 默认主光方向同族, 结果确定)。
            float DirLen = length(DirVec);
            float3 L = DirLen > 1e-8 ? DirVec / DirLen : float3(0.0, -1.0, 0.0);
            float NoL = max(dot(N, L), 0.0);
            float3 Contribution = Entry.ColorIntensity.rgb * NoL;
            if (Frame.FrameParams.z > 0.5 && I == Lights.ShadowLightIndex)
            {
                Contribution *= Shadow;
            }
            Lighting += Contribution;
        }
    }

    return float4(Input.Color.rgb * Lighting, Input.Color.a);
}
