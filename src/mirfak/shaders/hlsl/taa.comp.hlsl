// taa.comp.hlsl — #10 TAA(相机运动重投影 + 邻域钳制 + 历史混合)。
// 输入: Set0/Binding0 = 帧 UBO(PrevViewProj/JitterParams/ViewParams);
//       Set0/Binding1 = 当前场景色 CIS; Binding2 = 历史 CIS; Binding3 = 深度 CIS;
// 输出: Set0/Binding4 = RWTexture2D<float4>(rgba16f, 输出 + 新历史写入)。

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
    float4   JitterParams;  // xy = 本帧 NDC 抖动, zw = 上帧
    float4   PadTail;
    float4   FogParams[2];  // #11 雾: [0]={color,density}, [1]={heightFalloff,start,end,enabled}
    float4   SsrParams;      // #12 SSR: {步长, 步数, 强度, 细化步数}
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] Texture2D CurrentTex : register(t1);
[[vk::binding(1, 0)]] SamplerState CurrentSmp : register(s1);
[[vk::binding(2, 0)]] Texture2D HistoryTex : register(t2);
[[vk::binding(2, 0)]] SamplerState HistorySmp : register(s2);
[[vk::binding(3, 0)]] Texture2D DepthTex : register(t3);
[[vk::binding(3, 0)]] SamplerState DepthSmp : register(s3);
[[vk::binding(4, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> OutTex : register(u4);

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
    float4 Clip = float4(Uv * 2.0 - 1.0, Depth, 1.0);
    float4 World = mul(Frame.InvViewProj, Clip);
    World.xyz /= max(World.w, 1e-8);
    float4 ClipPrev = mul(Frame.PrevViewProj, World);
    float2 PrevUv = ClipPrev.xy / max(ClipPrev.w, 1e-8) * 0.5 + 0.5;
    // 本帧抖动在渲染时已施加(当前帧用抖动后 VP), 历史像素偏移补偿。
    PrevUv += Frame.JitterParams.xy * 0.5 - Frame.JitterParams.zw * 0.5;

    float3 Current = CurrentTex.SampleLevel(CurrentSmp, Uv, 0).rgb;
    float3 History = HistoryTex.SampleLevel(HistorySmp, PrevUv, 0).rgb;

    // 3×3 邻域颜色包围盒钳制(闪烁/拖影抑制)。
    float3 MinC = Current;
    float3 MaxC = Current;
    [unroll]
    for (int Y = -1; Y <= 1; ++Y)
    {
        [unroll]
        for (int X = -1; X <= 1; ++X)
        {
            float3 C = CurrentTex.SampleLevel(CurrentSmp, Uv + float2(X, Y) / float2(Width, Height), 0).rgb;
            MinC = min(MinC, C);
            MaxC = max(MaxC, C);
        }
    }
    History = clamp(History, MinC, MaxC);

    float2 Velocity = (Uv - PrevUv) * float2(Width, Height);
    float VelLen = length(Velocity);
    float Blend = lerp(0.08, 0.25, saturate(VelLen / 8.0));
    float3 Result = lerp(History, Current, Blend);
    OutTex[Dtid.xy] = float4(Result, 1.0);
}
