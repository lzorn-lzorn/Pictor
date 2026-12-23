// bloom_composite.frag.hlsl — #10/#11 合成: 曝光 → ACES → +Bloom → 雾(高度雾 +
// 体积雾光线步进) → ×AO。
// Set0/Binding0/1/2 = 场景色/Bloom/AO CIS; Binding3 = 深度 CIS; Binding4 = 帧 UBO。
// Push = {Strength, Exposure, ToneMapStrength, AoStrength}(16B)。输出写入
// backbuffer(硬件按目标格式编码)。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SceneColor : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SceneSmp   : register(s0);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] Texture2D    BloomTex   : register(t1);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] SamplerState BloomSmp   : register(s1);
[[vk::combinedImageSampler]] [[vk::binding(2, 0)]] Texture2D    AoTex      : register(t2);
[[vk::combinedImageSampler]] [[vk::binding(2, 0)]] SamplerState AoSmp      : register(s2);
[[vk::combinedImageSampler]] [[vk::binding(3, 0)]] Texture2D    DepthTex   : register(t3);
[[vk::combinedImageSampler]] [[vk::binding(3, 0)]] SamplerState DepthSmp   : register(s3);
[[vk::combinedImageSampler]] [[vk::binding(5, 0)]] Texture2D    SsrTex     : register(t5);
[[vk::combinedImageSampler]] [[vk::binding(5, 0)]] SamplerState SsrSmp     : register(s5);

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;
    float4   FrameParams;
    float4   Ambient;
    float4   PostProcess[4];
    float4x4 PrevViewProj;
    float4   JitterParams;
    float4   PadTail;
    float4   FogParams[2];
};
[[vk::binding(4, 0)]] ConstantBuffer<SceneFrame> Frame : register(b4);

struct BloomCompositePush
{
    float Strength;
    float Exposure;
    float ToneMapStrength;
    float AoStrength;
    float SsrStrength;
    float Pad0;
    float Pad1;
    float Pad2;
};

[[vk::push_constant]] BloomCompositePush Push;

struct PSInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

// ACES(近似拟合, Narkowicz): 线性 → 色调映射。
float3 AcesTonemap(float3 X)
{
    const float A = 2.51, B = 0.03, C = 2.43, D = 0.59, E = 0.14;
    return clamp((X * (A * X + B)) / (X * (C * X + D) + E), 0.0, 1.0);
}

// 深度 → 世界位置。
float3 DepthToWorld(float2 Uv, float Depth)
{
    float4 Clip = float4(Uv * 2.0 - 1.0, Depth, 1.0);
    float4 World = mul(Frame.InvViewProj, Clip);
    return World.xyz / max(World.w, 1e-8);
}

// 解析高度雾密度(指数高度衰减)。
float FogDensityAt(float3 WorldPos)
{
    float4 P = Frame.FogParams[1];
    float Height = max(WorldPos.y - P.y, 0.0);
    return Frame.FogParams[0].w * exp(-P.x * Height);
}

float4 main(PSInput Input) : SV_Target
{
    float3 Color = SceneColor.Sample(SceneSmp, Input.UV).rgb;
    float3 Bloom = BloomTex.Sample(BloomSmp, Input.UV).rgb;
    Color *= Push.Exposure;
    Color = lerp(Color, AcesTonemap(Color), Push.ToneMapStrength);
    Color += Bloom * Push.Strength;

    // ---- #11 雾(高度雾 + 体积雾光线步进; 启用开关 FogParams[1].w) ----
    float FogEnabled = Frame.FogParams[1].w;
    if (FogEnabled > 0.5)
    {
        float3 FogColor = Frame.FogParams[0].rgb;
        float Depth = DepthTex.Sample(DepthSmp, Input.UV).r;
        float3 WorldPos = DepthToWorld(Input.UV, Depth);
        float3 RayOrigin = Frame.CameraPos.xyz;
        float3 RayDir = WorldPos - RayOrigin;
        float TotalDist = length(RayDir);
        RayDir /= max(TotalDist, 1e-4);

        // 高度雾透射率(分段中点积分, 8 步)。
        float Step = min(TotalDist, 400.0) / 8.0;
        float OpticalDepth = 0.0;
        // 体积散射(朝向太阳的 in-scatter 累积)。
        float3 SunDir = normalize(float3(0.35, 0.7, 0.2));
        float3 InScatter = 0.0;
        [unroll]
        for (int I = 0; I < 8; ++I)
        {
            float3 P = RayOrigin + RayDir * (float(I) + 0.5) * Step;
            float D = FogDensityAt(P);
            OpticalDepth += D * Step;
            float Phase = 0.5 + 0.5 * pow(max(dot(RayDir, -SunDir), 0.0), 2.0);
            InScatter += D * Phase * Step;
        }
        float Transmittance = exp(-OpticalDepth);
        // 体积光柱(太阳方向散射 × 密度 → 暖色)。
        float3 VolumeTint = FogColor * (float3(1.0, 0.92, 0.8) * 1.2);
        float3 Fogged = Color * Transmittance + FogColor * (1.0 - Transmittance);
        Fogged += VolumeTint * (1.0 - exp(-InScatter * 0.02));
        Color = Fogged;
    }

    float Ao = AoTex.Sample(AoSmp, Input.UV).r;
    Color *= lerp(1.0, Ao, Push.AoStrength);
    // #12 SSR: 屏幕空间反射叠加(强度经 push; 关闭时纹理=场景色自身 + 强度 0)。
    float3 Ssr = SsrTex.Sample(SsrSmp, Input.UV).rgb;
    Color += Ssr * Push.SsrStrength;
    return float4(Color, 1.0);
}
