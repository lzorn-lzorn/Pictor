// ssao.comp.hlsl — #10 SSAO(半分辨率, 视空间半球采样 + 视深比较)。
// 输入: Set0/Binding0 = 帧 UBO(InvViewProj/ViewProj/ViewParams/SsaoParams);
//       Set0/Binding1 = 深度 CIS(Nearest 采样);
// 输出: Set0/Binding2 = RWTexture2D<float>(r16f, 半分辨率 AO)。
// 参数(Frame.PostProcess[3] SsaoParams): x = 半径, y = 强度, z = 幂, w = 偏置。
// 遮蔽判据: 样本点沿半球方向步进 → 投影回屏 → 若该处表面视深比样本点
// 更近(样本被几何挡住)则记遮蔽, 距离窗内平滑(经典视空间 SSAO)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;
    float4   Ambient;
    float4   PostProcess[4];
    float4x4 PrevViewProj;
    float4   JitterParams;
    float4   PadTail;
    float4   FogParams[2];  // #11 雾: [0]={color,density}, [1]={heightFalloff,start,end,enabled}
    float4   SsrParams;      // #12 SSR: {步长, 步数, 强度, 细化步数}
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] Texture2D DepthTex : register(t1);
[[vk::binding(1, 0)]] SamplerState DepthSmp : register(s1);
[[vk::binding(2, 0)]] [[vk::image_format("r16f")]] RWTexture2D<float> AoTex : register(u2);

// 深度(0..1) → 视空间深度(标准透视反演)。
float DepthToViewZ(float Depth)
{
    float N = max(Frame.ViewParams.x, 1e-4);
    float F = max(Frame.ViewParams.y, N + 1e-3);
    return (N * F) / max(F - Depth * (F - N), 1e-5);
}

// 深度 + UV → 世界位置。
float3 DepthToWorld(float2 Uv, float Depth)
{
    float4 Clip = float4(Uv * 2.0 - 1.0, Depth, 1.0);
    float4 World = mul(Frame.InvViewProj, Clip);
    return World.xyz / max(World.w, 1e-8);
}

[numthreads(8, 8, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    float Width  = max(Frame.ViewParams.z, 1.0);
    float Height = max(Frame.ViewParams.w, 1.0);
    float2 HalfRes = float2(ceil(Width * 0.5), ceil(Height * 0.5));
    float2 Uv = (float2(Dtid.xy) + 0.5) / HalfRes;
    if (Uv.x > 1.0 || Uv.y > 1.0)
    {
        return;
    }

    float Radius = Frame.PostProcess[3].x;
    float Strength = Frame.PostProcess[3].y;
    float Power = max(Frame.PostProcess[3].z, 0.01);
    float Bias = Frame.PostProcess[3].w;

    float Depth = DepthTex.SampleLevel(DepthSmp, Uv, 0).r;
    if (Depth >= 1.0)
    {
        AoTex[Dtid.xy] = 1.0;   // 远平面/无几何: 无遮蔽
        return;
    }
    float3 P = DepthToWorld(Uv, Depth);
    float PViewZ = DepthToViewZ(Depth);
    float2 Texel = 1.0 / float2(Width, Height);
    float3 Px = DepthToWorld(Uv + float2(Texel.x, 0.0), DepthTex.SampleLevel(DepthSmp, Uv + float2(Texel.x, 0.0), 0).r);
    float3 Py = DepthToWorld(Uv + float2(0.0, Texel.y), DepthTex.SampleLevel(DepthSmp, Uv + float2(0.0, Texel.y), 0).r);
    float3 N = normalize(cross(Px - P, Py - P));

    // 切线基(噪声角旋转)。
    float NoiseAngle = frac(sin(dot(P.xy, float2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    float3 T = normalize(cross(N, abs(N.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    float3 B = cross(N, T);
    float2 Rot = float2(cos(NoiseAngle), sin(NoiseAngle));
    T = T * Rot.x + B * Rot.y;
    B = cross(N, T);

    float Occlusion = 0.0;
    [unroll]
    for (int I = 0; I < 16; ++I)
    {
        // 余弦加权半球方向(固定 16 向)。
        float A1 = float(I) * 2.3999632;           // 黄金角
        float CosT = 1.0 - float(I + 1) / 17.0;
        float SinT = sqrt(max(1.0 - CosT * CosT, 0.0));
        float3 Dir = normalize(T * (cos(A1) * SinT) + B * (sin(A1) * SinT) + N * CosT);
        float SampleR = Radius * (0.15 + 0.85 * frac(sin(float(I) * 91.3458) * 47453.5453));
        float3 SamplePos = P + Dir * SampleR;

        float4 ClipS = mul(Frame.ViewProj, float4(SamplePos, 1.0));
        float2 UvS = ClipS.xy / max(ClipS.w, 1e-8) * 0.5 + 0.5;
        if (UvS.x < 0.0 || UvS.x > 1.0 || UvS.y < 0.0 || UvS.y > 1.0)
        {
            continue;
        }
        float SampleViewZ = max(ClipS.w, 1e-4);
        float SurfViewZ = DepthToViewZ(DepthTex.SampleLevel(DepthSmp, UvS, 0).r);
        // 表面比样本点更近 → 样本被几何挡住; 距离窗平滑。
        float Delta = SurfViewZ - SampleViewZ + Bias;
        Occlusion += saturate(1.0 - SurfViewZ / SampleViewZ) * smoothstep(-Radius * 0.25, Radius * 0.75, -Delta);
    }
    Occlusion = saturate(Occlusion / 16.0) * Strength;
    AoTex[Dtid.xy] = pow(1.0 - Occlusion, Power);
}
