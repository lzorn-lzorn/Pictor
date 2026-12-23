// env_cubemap.comp.hlsl — #9 程序化环境立方体贴图(天空渐变 + 太阳盘; 天空/
// 大气散射(#8)落地前的 IBL 兜底输入)。
// 每次 dispatch 写一个 (mip, face): 尺寸 = 64 >> mip, 层 = Face(6 层数组视图)。
// 太阳方向/强度经 push 传入; mip 越高太阳光斑越宽(预滤波近似)。
// Set0/Binding0 = RWTexture2DArray<float4>(RGBA16F 存储图像)。

[[vk::binding(0, 0)]] [[vk::image_format("rgba16f")]] RWTexture2DArray<float4> Env : register(u0);

struct EnvPush
{
    uint4  Params;    // x = face, y = mip, z/w 预留
    float4 SunDir;    // xyz = 太阳方向, w = 强度
};

[[vk::push_constant]] EnvPush Push;

// 数组层方向 → 世界方向(与 Vulkan 立方体贴图层序约定: +X,-X,+Y,-Y,+Z,-Z)。
float3 LayerToDir(uint Face, float2 Uv)
{
    float2 P = Uv * 2.0 - 1.0;   // [-1,1]
    if (Face == 0u)      return float3( 1.0, -P.y, -P.x);
    else if (Face == 1u) return float3(-1.0, -P.y,  P.x);
    else if (Face == 2u) return float3( P.x,  1.0,  P.y);
    else if (Face == 3u) return float3( P.x, -1.0, -P.y);
    else if (Face == 4u) return float3( P.x, -P.y,  1.0);
    else                 return float3(-P.x, -P.y, -1.0);
}

[numthreads(8, 8, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    uint Mip = Push.Params.y;
    uint Size = 64u >> Mip;
    Size = max(Size, 1u);
    if (Dtid.x >= Size || Dtid.y >= Size)
    {
        return;
    }
    float2 Uv = (float2(Dtid.xy) + 0.5) / float(Size);
    float3 Dir = normalize(LayerToDir(Push.Params.x, Uv));

    // 天空渐变(地平线暖 → 天顶蓝); 地面暗灰。
    float Horizon = clamp(Dir.y * 4.0 + 0.25, 0.0, 1.0);
    float3 Sky = lerp(float3(0.25, 0.32, 0.45), float3(0.05, 0.12, 0.30), clamp(Dir.y, 0.0, 1.0));
    Sky = lerp(float3(0.6, 0.5, 0.42), Sky, Horizon);
    float3 Ground = float3(0.08, 0.09, 0.10);
    float3 Color = Dir.y >= 0.0 ? Sky : Ground;

    // 太阳盘 + 光晕(mip 越高越宽 → 粗糙镜面的预滤波近似)。
    float3 SunDir = normalize(Push.SunDir.xyz + float3(0.0001, 0.0002, 0.0003));
    float CosSun = dot(Dir, SunDir);
    float SunExp = lerp(1024.0, 64.0, float(Mip) / 3.0);
    float3 Sun = float3(1.0, 0.92, 0.80) * pow(saturate(CosSun), SunExp) * Push.SunDir.w;
    Sun += float3(1.0, 0.7, 0.4) * pow(saturate(CosSun), SunExp * 0.02 + 2.0) * Push.SunDir.w * 0.08;

    Env[uint3(Dtid.xy, Push.Params.x)] = float4(Color + Sun, 1.0);
}
