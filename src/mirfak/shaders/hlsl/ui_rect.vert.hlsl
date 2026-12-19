// ui_rect.vert.hlsl — UI 矩形顶点阶段: 逻辑坐标经正交投影到 NDC。
// 输入: location0 = float2 位置(逻辑坐标, Y 向下), location1 = float2 UV(0..1),
//       location2 = float4 色。
// 输出额外携带像素坐标 PIXEL0(圆角 SDF 在像素空间计算)。
// Set0/Binding0 = UI 视口 UBO(投影矩阵)。

struct UIViewport
{
    float4x4 Projection;   // 逻辑坐标 -> NDC
};

[[vk::binding(0, 0)]] ConstantBuffer<UIViewport> Viewport : register(b0);

struct VSInput
{
    float2 Position : ATTRIBUTE0;
    float2 UV       : ATTRIBUTE1;
    float4 Color    : ATTRIBUTE2;
};

struct VSOutput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
    float4 Color    : COLOR0;
    float2 Pixel    : PIXEL0;
};

VSOutput main(VSInput Input)
{
    VSOutput Out;
    Out.Position = mul(Viewport.Projection, float4(Input.Position, 0.0, 1.0));
    Out.UV       = Input.UV;
    Out.Color    = Input.Color;
    Out.Pixel    = Input.Position;
    return Out;
}
