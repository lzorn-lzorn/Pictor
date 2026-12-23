// ssr.comp.hlsl — #12 屏幕空间反射(视空间 raymarch + 二分细化)。
// 输入: Set0/Binding0 = 帧 UBO(ViewProj/InvViewProj/ViewParams/SsrParams);
//       Set0/Binding1 = 场景色 CIS; Binding2 = 深度 CIS;
// 输出: Set0/Binding3 = RWTexture2D<float4>(rgba16f, 反射纹理)。
// 参数(Frame.SsrParams): x = 最大步长, y = 步数, z = 强度, w = 粗细化步数。
// 输出为设备级纹理(手工屏障; 与 SSAO/TAA 同模式)。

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
    float4   FogParams[2];
    float4   SsrParams;     // x = 最大步长, y = 步数, z = 强度, w = 细化步数
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] Texture2D SceneTex : register(t1);
[[vk::binding(1, 0)]] SamplerState SceneSmp : register(s1);
[[vk::binding(2, 0)]] Texture2D DepthTex : register(t2);
[[vk::binding(2, 0)]] SamplerState DepthSmp : register(s2);
[[vk::binding(3, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> OutRefl : register(u3);

// 深度(0..1) → 视空间深度。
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

// 世界 → 裁剪(视深 = w)。
float4 WorldToClip(float3 P)
{
    return mul(Frame.ViewProj, float4(P, 1.0));
}

[numthreads(8, 8, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    float Width  = max(Frame.ViewParams.z, 1.0);
    float Height = max(Frame.ViewParams.w, 1.0);
    if (Dtid.x >= uint(Width) || Dtid.y >= uint(Height))
    {
        return;
    }
    float2 Uv = (float2(Dtid.xy) + 0.5) / float2(Width, Height);

    float Depth = DepthTex.SampleLevel(DepthSmp, Uv, 0).r;
    if (Depth >= 1.0)
    {
        OutRefl[Dtid.xy] = 0.0;
        return;
    }
    float3 P = DepthToWorld(Uv, Depth);
    float2 Texel = 1.0 / float2(Width, Height);
    float3 Px = DepthToWorld(Uv + float2(Texel.x, 0.0), DepthTex.SampleLevel(DepthSmp, Uv + float2(Texel.x, 0.0), 0).r);
    float3 Py = DepthToWorld(Uv + float2(0.0, Texel.y), DepthTex.SampleLevel(DepthSmp, Uv + float2(0.0, Texel.y), 0).r);
    float3 N = normalize(cross(Px - P, Py - P));
    float3 V = normalize(Frame.CameraPos.xyz - P);
    float3 R = normalize(reflect(-V, N));
    // 反射背向相机 → 无贡献。
    float NoV = max(dot(N, V), 1e-3);
    float Fresnel = 0.04 + 0.96 * pow(1.0 - NoV, 5.0);
    if (Fresnel < 0.02)
    {
        OutRefl[Dtid.xy] = 0.0;
        return;
    }

    float StartViewZ = DepthToViewZ(Depth);
    float StepLen = Frame.SsrParams.x;          // 视空间步长
    uint  Steps = uint(Frame.SsrParams.y + 0.5);
    uint  Refines = uint(Frame.SsrParams.w + 0.5);

    // 射线起点 + 最大视深终点(按步数限幅)。
    float3 RayPos = P + R * 0.02;
    float3 RayDir = R;
    float MaxViewZ = StartViewZ + StepLen * float(Steps);

    float2 HitUv = -1.0;
    // 线性 march: 射线视深 = 投影后 w(视空间 z)。
    for (uint I = 0; I < Steps; ++I)
    {
        RayPos += RayDir * StepLen;
        float4 Clip = WorldToClip(RayPos);
        float RayViewZ = Clip.w;
        if (RayViewZ > MaxViewZ)
        {
            break;
        }
        float2 UvS = Clip.xy / max(Clip.w, 1e-8) * 0.5 + 0.5;
        if (UvS.x < 0.0 || UvS.x > 1.0 || UvS.y < 0.0 || UvS.y > 1.0)
        {
            break;
        }
        float SceneViewZ = DepthToViewZ(DepthTex.SampleLevel(DepthSmp, UvS, 0).r);
        // 射线越过了表面(场景深度比射线更近)且差距在阈值内 → 候选命中。
        float Delta = SceneViewZ - RayViewZ;
        if (Delta < 0.0 && Delta > -StepLen * 2.0)
        {
            HitUv = UvS;
            break;
        }
    }
    // 二分细化。
    float RefineStep = StepLen * 0.5;
    for (uint I = 0; I < Refines && HitUv.x >= 0.0; ++I)
    {
        RefineStep *= 0.5;
        RayPos -= RayDir * RefineStep;
        float4 Clip = WorldToClip(RayPos);
        float2 UvS = Clip.xy / max(Clip.w, 1e-8) * 0.5 + 0.5;
        if (UvS.x < 0.0 || UvS.x > 1.0 || UvS.y < 0.0 || UvS.y > 1.0)
        {
            continue;
        }
        float SceneViewZ = DepthToViewZ(DepthTex.SampleLevel(DepthSmp, UvS, 0).r);
        if (SceneViewZ < DepthToViewZ(DepthTex.SampleLevel(DepthSmp, HitUv, 0).r))
        {
            HitUv = UvS;
        }
    }

    if (HitUv.x < 0.0)
    {
        OutRefl[Dtid.xy] = 0.0;
        return;
    }
    // 边缘衰减(Fresnel) + 屏幕边缘淡出。
    float2 Edge = abs(HitUv * 2.0 - 1.0);
    float EdgeFade = 1.0 - smoothstep(0.7, 1.0, max(Edge.x, Edge.y));
    float3 Refl = SceneTex.SampleLevel(SceneSmp, HitUv, 0).rgb;
    OutRefl[Dtid.xy] = float4(Refl * Fresnel * Frame.SsrParams.z * EdgeFade, 1.0);
}
