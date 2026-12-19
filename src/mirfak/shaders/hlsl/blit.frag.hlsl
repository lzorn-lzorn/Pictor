// blit.frag.hlsl — 全屏复制(线性采样), 供离屏读回/后处理占位。

[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D    SrcTex : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState SrcSmp : register(s0);

struct PSInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

float4 main(PSInput Input) : SV_Target
{
    return SrcTex.Sample(SrcSmp, Input.UV);
}
