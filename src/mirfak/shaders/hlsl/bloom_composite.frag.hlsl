// bloom_composite.frag.hlsl — Bloom 合成: 场景色 + Bloom×Strength → backbuffer。
// Set0/Binding0 = 场景色组合采样器; Set0/Binding1 = Bloom 结果组合采样器
// (Bloom 关闭时绑定场景色自身, Strength=0 → 直通)。
// Push = {Strength, pad, pad, pad}(16B)。输出直接写入 backbuffer(硬件按目标
// 格式编码: BGRA8_sRGB 由硬件写时编码, UNorm 原样量化 —— 与旧直通路径一致)。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SceneColor : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SceneSmp   : register(s0);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] Texture2D    BloomTex   : register(t1);
[[vk::combinedImageSampler]] [[vk::binding(1, 0)]] SamplerState BloomSmp   : register(s1);

struct BloomCompositePush
{
    float Strength;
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

float4 main(PSInput Input) : SV_Target
{
    float3 Color = SceneColor.Sample(SceneSmp, Input.UV).rgb;
    float3 Bloom = BloomTex.Sample(BloomSmp, Input.UV).rgb;
    return float4(Color + Bloom * Push.Strength, 1.0);
}
