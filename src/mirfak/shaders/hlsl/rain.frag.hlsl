// rain.frag.hlsl — 降雨粒子片元阶段(引擎内建; alpha 混合, 无深度写入)
//
// 颜色 = Rain.Color × 强度; alpha 沿雨丝渐变(Fade)+ 整体强度缩放。
// 混合状态由管线控制(SrcAlpha / OneMinusSrcAlpha, 深度测试开/写入关):
// 雨在几何之上叠加, 不写深度。

struct RainUniforms
{
    float4 Color;        // rgb + alpha 乘数
    float4 Params;       // x = 强度(0..1), y = 丝宽, z = 丝长, w = 开关
    uint   Count;
    uint   Pad0, Pad1, Pad2;
};

[[vk::binding(1, 0)]] ConstantBuffer<RainUniforms> Rain : register(b1);

struct PSInput
{
    float4 Position : SV_Position;
    float  Fade     : TEXCOORD0;
};

float4 main(PSInput Input) : SV_Target
{
    float Alpha = Rain.Color.a * Rain.Params.x * Input.Fade;
    if (Alpha < 0.004)
    {
        discard;   // 近透明像素: 避免混合噪声
    }
    return float4(Rain.Color.rgb, Alpha);
}
