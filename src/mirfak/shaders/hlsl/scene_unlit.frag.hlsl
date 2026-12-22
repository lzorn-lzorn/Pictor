// scene_unlit.frag.hlsl — 场景片元阶段(B2: 前向+聚类光照)。
// 光照 = 环境光 + Σ 方向光 N·L(主方向光 × PCF 3×3 阴影因子)+ Σ 点光
// (cluster 列表, 衰减 1/d² × smooth 截断)。
// Set0/Binding2 = 阴影图组合采样器(深度比较, 同 set/binding 的 Texture2D +
// SamplerComparisonState 由 DXC 合并为 combined image sampler); 阴影禁用时
// 绑定 1×1 D16 白图(值 1.0 → 全不阴影), UV 出 [0,1] 亦返回不阴影。
// Set1/Binding4 = ClusterOffsets(RO, uint/cluster = 灯光计数; 首偏移 =
//                 clusterIndex×32 隐含); Set1/Binding5 = LightIndexList(RO)。
// cluster 寻址: SV_Position → tile(16×16)→ 视深(1/w_clip)对数切片(64)→
// clusterIndex = (slice×TilesY + tileY)×TilesX + tileX(与 cluster.comp 同编码)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4]; // 后处理数值段(64B, W6 占位; M3 填语义); 192B → 256B
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // xyz = dir/pos, w = Type(0 方向, 1 点)
    float4     ConeParams;         // inner, outer, sourceRadius, bias
    float4x4   ShadowViewProj;     // 阴影光 VP(完整列主序; 禁用时全零)
};

struct SceneLights
{
    uint    Count;
    uint    ShadowLightIndex;   // 无 = ~0
    uint    Pad0;
    uint    Pad1;
    SceneLightEntry Lights[64];
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] ConstantBuffer<SceneLights> Lights : register(b1);
[[vk::binding(2, 0)]] Texture2D ShadowMap : register(t2);
[[vk::binding(2, 0)]] SamplerComparisonState ShadowSampler : register(s2);

[[vk::binding(4, 1)]] StructuredBuffer<uint> ClusterOffsets : register(t4);
[[vk::binding(5, 1)]] StructuredBuffer<uint> LightIndexList : register(t5);

static const uint CLUSTER_TILE_SIZE   = 16;
static const uint CLUSTER_SLICE_COUNT = 64;
static const uint CLUSTER_MAX_LIGHTS  = 32;

struct PSInput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float4 LightClip : TEXCOORD2;
};

// PCF 3×3 深度比较阴影因子: 1.0 = 全亮, 0.0 = 全暗。
float SamplePcf3x3(float4 LightClip, float Bias)
{
    float3 Ndc = LightClip.xyz / LightClip.w;
    // Vulkan 约定: 渲染时 NDC y=-1 → 帧缓冲底部(视口原点左上、高向下),
    // 而图像采样 v=0 → 顶行 —— 直接 Ndc.y*0.5+0.5 会垂直镜像, 阴影整体
    // 错位并伴随满屏深度痤疮。y 分量必须翻转。
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x < 0.0 || Uv.x > 1.0 || Uv.y < 0.0 || Uv.y > 1.0)
    {
        return 1.0;   // UV 出 [0,1] → 不阴影(与采样器 border white 双保险)
    }
    float MapSize = max(Frame.FrameParams.w, 1.0);
    float2 Texel = 1.0 / MapSize;
    float Ref = Ndc.z - Bias;
    float Sum = 0.0;
    [unroll]
    for (int Y = -1; Y <= 1; ++Y)
    {
        [unroll]
        for (int X = -1; X <= 1; ++X)
        {
            Sum += ShadowMap.SampleCmpLevelZero(ShadowSampler, Uv + float2(X, Y) * Texel, Ref);
        }
    }
    return Sum / 9.0;
}

float4 main(PSInput Input) : SV_Target
{
    // 零法线(调试线约定)→ 确定性退化为无光照(仅环境光):
    // normalize(0) 为未定义行为, 其 NaN 在不同优化路径下表现不一。
    float NLen = dot(Input.Normal, Input.Normal);
    float3 N = NLen > 1e-8f ? Input.Normal * rsqrt(NLen) : float3(0.0, 0.0, 0.0);
    float3 Lighting = Frame.Ambient.rgb;

    // 阴影: 仅在启用时采样; 主方向光 = ShadowLightIndex(构建期已保证 < Count)。
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    float Shadow = 1.0;
    if (Frame.FrameParams.z > 0.5)
    {
        Shadow = SamplePcf3x3(Input.LightClip, Lights.Lights[ShadowIdx].ConeParams.w);
    }

    if (Lights.Count == 0)
    {
        // 无灯光: 保持 v1 默认主光近似。
        float3 L = normalize(float3(0.3, 1.0, 0.2));
        Lighting += max(dot(N, L), 0.0) * 0.6;
    }
    else
    {
        // 方向光全遍历(有阴影的主方向光乘 PCF 因子; 点光走下方 cluster 列表)。
        [loop]
        for (uint I = 0; I < Lights.Count; ++I)
        {
            SceneLightEntry Entry = Lights.Lights[I];
            if (Entry.DirOrPos.w > 0.5)
            {
                continue;   // 点/聚光: cluster 列表
            }
            float3 L = normalize(Entry.DirOrPos.xyz);
            float NoL = max(dot(N, L), 0.0);
            float3 Contribution = Entry.ColorIntensity.rgb * NoL;
            if (Frame.FrameParams.z > 0.5 && I == Lights.ShadowLightIndex)
            {
                Contribution *= Shadow;
            }
            Lighting += Contribution;
        }

        // 点光: 前向+ cluster 列表(SV_Position → tile → 视深切片 → cluster)。
        float Width  = max(Frame.ViewParams.z, 1.0);
        float Height = max(Frame.ViewParams.w, 1.0);
        uint2 Tile = uint2(Input.Position.xy / float(CLUSTER_TILE_SIZE));
        uint TilesX = max(uint(ceil(Width  / float(CLUSTER_TILE_SIZE))), 1u);
        uint TilesY = max(uint(ceil(Height / float(CLUSTER_TILE_SIZE))), 1u);
        float Near = max(Frame.ViewParams.x, 1e-4f);
        float Far  = max(Frame.ViewParams.y, Near + 1e-3f);
        // 视空间深度: 标准透视下 SV_Position.w = w_clip = -z_view(视深),
        // 直接即正距离。曾误取 1/w(负值 → log2 NaN → cluster 索引 NaN →
        // 垃圾灯光计数导致满屏错误光照)。与 cluster.comp 的切片划分一致。
        float ViewDepth = max(Input.Position.w, Near);
        float SliceScale = float(CLUSTER_SLICE_COUNT) / max(log2(Far / Near), 1e-6f);
        uint Slice = uint(clamp(floor(log2(max(ViewDepth, Near) / Near) * SliceScale),
                                0.0, float(CLUSTER_SLICE_COUNT - 1u)));
        uint ClusterIndex = (Slice * TilesY + Tile.y) * TilesX + Tile.x;
        uint LightCount = min(ClusterOffsets[ClusterIndex], CLUSTER_MAX_LIGHTS);
        uint Base = ClusterIndex * CLUSTER_MAX_LIGHTS;
        [loop]
        for (uint J = 0; J < LightCount; ++J)
        {
            SceneLightEntry Entry = Lights.Lights[LightIndexList[Base + J]];
            float Range = Entry.ColorIntensity.w;
            if (Range <= 0.0)
            {
                continue;
            }
            float3 ToLight = Entry.DirOrPos.xyz - Input.WorldPos;
            float Dist2 = dot(ToLight, ToLight);
            float Range2 = Range * Range;
            // 1/d² 衰减 × smooth 截断(到 Range 处平滑归零)。
            float Atten01 = clamp(1.0 - Dist2 / Range2, 0.0, 1.0);
            float Atten = (Atten01 * Atten01) / max(Dist2, 1e-4f);
            float3 L = ToLight * rsqrt(max(Dist2, 1e-12f));
            float NoL = max(dot(N, L), 0.0);
            Lighting += Entry.ColorIntensity.rgb * (NoL * Atten);
        }
    }

    return float4(Input.Color.rgb * Lighting, Input.Color.a);
}
