// bloom_blur.frag.hlsl — Bloom 9-tap 高斯模糊(H/V 分离, 半分辨率 RGBA16F)。
// Set0/Binding0 = 输入组合采样器; Push = {dir.xy, texelSize.xy}(32B)。
// 权重(σ≈1 的 9-tap 高斯): 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SrcTex : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SrcSmp : register(s0);

struct BloomBlurPush
{
    float2 Direction;   // (1,0) = H, (0,1) = V
    float2 TexelSize;   // 1 / 半分辨率尺寸
    float4 Pad;         // 对齐到 32B
};

[[vk::push_constant]] BloomBlurPush Push;

struct PSInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

static const float GaussianWeights[5] =
{
    0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216
};

float4 main(PSInput Input) : SV_Target
{
    float4 Sum = SrcTex.Sample(SrcSmp, Input.UV) * GaussianWeights[0];
    [unroll]
    for (int I = 1; I < 5; ++I)
    {
        float2 Offset = Push.Direction * Push.TexelSize * float(I);
        Sum += SrcTex.Sample(SrcSmp, Input.UV + Offset) * GaussianWeights[I];
        Sum += SrcTex.Sample(SrcSmp, Input.UV - Offset) * GaussianWeights[I];
    }
    return Sum;
}
