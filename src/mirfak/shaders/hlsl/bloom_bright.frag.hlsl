// bloom_bright.frag.hlsl — Bloom 亮度提取(soft-knee 阈值, 半分辨率 RGBA16F)。
// Set0/Binding0 = 场景色组合采样器; Push = {Threshold, pad, pad, pad}(16B)。
// soft-knee: knee = threshold × 0.5;
//   luma = dot(rgb, 0.2126, 0.7152, 0.0722)
//   f    = clamp((luma - threshold + knee) / (2·knee), 0, 1) × luma / (luma + eps)
// 输出 = 场景色 × f(低于阈值的亮度被压到 0)。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SceneColor : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SceneSmp   : register(s0);

struct BloomBrightPush
{
    float Threshold;
    float Pad0;
    float Pad1;
    float Pad2;
};

[[vk::push_constant]] BloomBrightPush Push;

struct PSInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

float4 main(PSInput Input) : SV_Target
{
    float3 Color = SceneColor.Sample(SceneSmp, Input.UV).rgb;
    float Luma = dot(Color, float3(0.2126, 0.7152, 0.0722));
    float Knee = max(Push.Threshold * 0.5, 1e-4);
    float F = clamp((Luma - Push.Threshold + Knee) / (2.0 * Knee), 0.0, 1.0);
    float Weight = F * Luma / (Luma + 1e-4);
    return float4(Color * Weight, 1.0);
}
