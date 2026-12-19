// ui_rect.frag.hlsl — UI 矩形片元阶段: 圆角矩形覆盖 + 可选纹理 + 着色调制。
// Set1/Binding0 = 合成图像采样器(白图或图集)。
// Push = 每绘制命令参数:
//   Params = (圆角半径 px, 采样纹理 0/1, 抗锯齿宽度 px, 未用)
//   Rect   = (minX, minY, maxX, maxY) 逻辑像素矩形(与顶点同空间)

struct UiPush
{
    float4 Params;
    float4 Rect;
};

[[vk::push_constant]] UiPush Push;

[[vk::combinedImageSampler]] [[vk::binding(0, 1)]] Texture2D    RectTex : register(t0);
[[vk::combinedImageSampler]] [[vk::binding(0, 1)]] SamplerState RectSmp : register(s0);

struct PSInput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
    float4 Color    : COLOR0;
    float2 Pixel    : PIXEL0;
};

float RoundedRectCoveragePx(float2 P, float2 Center, float2 HalfSize, float Radius, float AaWidth)
{
    float2 Q = abs(P - Center) - HalfSize + Radius;
    float Dist = min(max(Q.x, Q.y), 0.0) + length(max(Q, 0.0)) - Radius;
    return 1.0 - smoothstep(-AaWidth, AaWidth, Dist);
}

float4 main(PSInput Input) : SV_Target
{
    float2 Center = 0.5 * (Push.Rect.xy + Push.Rect.zw);
    float2 HalfSize = 0.5 * (Push.Rect.zw - Push.Rect.xy);
    float Radius = min(Push.Params.x, min(HalfSize.x, HalfSize.y));
    float Coverage = RoundedRectCoveragePx(Input.Pixel, Center, HalfSize, Radius, max(Push.Params.z, 1.0));
    if (Coverage <= 0.0)
    {
        discard;
    }
    float4 TexColor = Push.Params.y > 0.5
        ? RectTex.Sample(RectSmp, Input.UV)
        : float4(1.0, 1.0, 1.0, 1.0);
    return float4(Input.Color.rgb * TexColor.rgb, Input.Color.a * TexColor.a * Coverage);
}
