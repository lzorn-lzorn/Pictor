// bloom_composite.frag.hlsl — #10 合成: 曝光 → ACES 色调映射 → +Bloom → ×AO。
// Set0/Binding0 = 场景色 CIS; Binding1 = Bloom CIS; Binding2 = AO CIS
// (SSAO 关闭时绑 1×1 白图, AoStrength=0 → 直通)。
// Push = {Strength, Exposure, ToneMapStrength, AoStrength}(16B)。输出写入
// backbuffer(硬件按目标格式编码)。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SceneColor : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SceneSmp   : register(s0);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] Texture2D    BloomTex   : register(t1);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] SamplerState BloomSmp   : register(s1);
[[vk::combinedImageSampler]] [[vk::binding(2, 0)]] Texture2D    AoTex      : register(t2);
[[vk::combinedImageSampler]] [[vk::binding(2, 0)]] SamplerState AoSmp      : register(s2);

struct BloomCompositePush
{
    float Strength;
    float Exposure;
    float ToneMapStrength;
    float AoStrength;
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

float4 main(PSInput Input) : SV_Target
{
    float3 Color = SceneColor.Sample(SceneSmp, Input.UV).rgb;
    float3 Bloom = BloomTex.Sample(BloomSmp, Input.UV).rgb;
    Color *= Push.Exposure;
    Color = lerp(Color, AcesTonemap(Color), Push.ToneMapStrength);
    Color += Bloom * Push.Strength;
    float Ao = AoTex.Sample(AoSmp, Input.UV).r;
    Color *= lerp(1.0, Ao, Push.AoStrength);
    return float4(Color, 1.0);
}
