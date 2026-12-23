// ssao_blur.comp.hlsl — #10 SSAO 模糊(8 向邻近平均, 半分辨率)。
// Set0/Binding0 = RWTexture2D<float>(r16f, 输入 AO);
// Set0/Binding1 = RWTexture2D<float>(r16f, 输出 AOBlur)。

[[vk::binding(0, 0)]] [[vk::image_format("r16f")]] RWTexture2D<float> AoIn : register(u0);
[[vk::binding(1, 0)]] [[vk::image_format("r16f")]] RWTexture2D<float> AoOut : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    int2 TexSize;
    AoIn.GetDimensions(TexSize.x, TexSize.y);
    if (Dtid.x >= uint(TexSize.x) || Dtid.y >= uint(TexSize.y))
    {
        return;
    }
    float Sum = 0.0;
    float Weight = 0.0;
    [unroll]
    for (int Y = -2; Y <= 2; ++Y)
    {
        [unroll]
        for (int X = -2; X <= 2; ++X)
        {
            int2 P = int2(Dtid.xy) + int2(X, Y);
            P = clamp(P, int2(0, 0), TexSize - 1);
            float W = 1.0 / (1.0 + float(X * X + Y * Y));
            Sum += AoIn[uint2(P)] * W;
            Weight += W;
        }
    }
    AoOut[Dtid.xy] = Sum / Weight;
}
