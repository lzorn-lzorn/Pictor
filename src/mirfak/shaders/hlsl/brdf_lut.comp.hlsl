// brdf_lut.comp.hlsl — #9 BRDF 积分查找表(分裂和, Karis 方法): 256×256 RG16F。
// 输出: x = A(镜面比例), y = B(镜面偏置), 采样坐标 (NoV, Roughness)。
// 一次性计算(启动帧): SceneRenderGraph 的 startup pass 在几何前 dispatch 1 次。
// Set0/Binding0 = RWTexture2D<float4>(RG16F 存储图像)。

[[vk::binding(0, 0)]] [[vk::image_format("rg16f")]] RWTexture2D<float4> OutLut : register(u0);

static const float PI = 3.14159265359;

float RadicalInverse_VdC(uint Bits)
{
    Bits = (Bits << 16u) | (Bits >> 16u);
    Bits = ((Bits & 0x55555555u) << 1u) | ((Bits & 0xAAAAAAAAu) >> 1u);
    Bits = ((Bits & 0x33333333u) << 2u) | ((Bits & 0xCCCCCCCCu) >> 2u);
    Bits = ((Bits & 0x0F0F0F0Fu) << 4u) | ((Bits & 0xF0F0F0F0u) >> 4u);
    Bits = ((Bits & 0x00FF00FFu) << 8u) | ((Bits & 0xFF00FF00u) >> 8u);
    return float(Bits) * 2.3283064365386963e-10;   // / 2^32
}

float2 Hammersley(uint I, uint N)
{
    return float2(float(I) / float(N), RadicalInverse_VdC(I));
}

// GGX 重要性采样(半程向量)。
float3 ImportanceSampleGGX(float2 Xi, float Roughness, float3 N)
{
    float A = Roughness * Roughness;
    float Phi = 2.0 * PI * Xi.x;
    float CosTheta = sqrt((1.0 - Xi.y) / (1.0 + (A * A - 1.0) * Xi.y));
    float SinTheta = sqrt(max(1.0 - CosTheta * CosTheta, 0.0));
    float3 H = float3(SinTheta * cos(Phi), SinTheta * sin(Phi), CosTheta);
    float3 Up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(Up, N));
    float3 B = cross(N, T);
    return normalize(T * H.x + B * H.y + N * H.z);
}

float G_SmithGGX(float NoV, float NoL, float Roughness)
{
    float K = (Roughness + 1.0) * (Roughness + 1.0) / 8.0;
    float G1V = NoV / (NoV * (1.0 - K) + K);
    float G1L = NoL / (NoL * (1.0 - K) + K);
    return G1V * G1L;
}

[numthreads(8, 8, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    const uint Size = 256;
    if (Dtid.x >= Size || Dtid.y >= Size)
    {
        return;
    }
    float NoV = (float(Dtid.x) + 0.5) / float(Size);
    float Roughness = (float(Dtid.y) + 0.5) / float(Size);
    NoV = max(NoV, 1e-4);
    Roughness = clamp(Roughness, 0.045, 1.0);

    float3 V = float3(sqrt(1.0 - NoV * NoV), 0.0, NoV);
    float3 N = float3(0.0, 0.0, 1.0);

    const uint SampleCount = 256;
    float A = 0.0;
    float B = 0.0;
    for (uint I = 0; I < SampleCount; ++I)
    {
        float2 Xi = Hammersley(I, SampleCount);
        float3 H = ImportanceSampleGGX(Xi, Roughness, N);
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float NoL = max(L.z, 0.0);
        float NoH = max(H.z, 0.0);
        float VoH = max(dot(V, H), 0.0);
        if (NoL > 0.0)
        {
            float G = G_SmithGGX(NoV, NoL, Roughness);
            float GVis = (G * VoH) / max(NoH * NoV, 1e-5);
            float Fc = pow(1.0 - VoH, 5.0);
            A += (1.0 - Fc) * GVis;
            B += Fc * GVis;
        }
    }
    OutLut[Dtid.xy] = float4(A / float(SampleCount), B / float(SampleCount), 0.0, 1.0);
}
