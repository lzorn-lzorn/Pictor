// cluster.comp.hlsl — 前向+灯光聚类(B2): 每线程一 cluster, 点光球-AABB 求交。
// tile 16×16px, Z 对数 64 切片(near..far), MaxLightsPerCluster = 32;
// cluster 总数 = ceil(W/16) × ceil(H/16) × 64, dispatch ceil(clusterCount/64)。
// 输入:
//   Set0/Binding0 = 帧 UBO(InvViewProj 重建 cluster 世界 AABB; near/far/宽高);
//   Set0/Binding1 = 灯光 UBO(点光按 Position/Range 求交; 方向光不进 cluster)。
// 输出(每 cluster 独占段, 无原子竞争):
//   Set1/Binding4 = ClusterOffsets(RW, uint/cluster)。v1 存该 cluster 灯光
//                   计数(首偏移恒 = clusterIndex×32 隐含; 紧凑聚类两级计数
//                   为后续扩展点);
//   Set1/Binding5 = LightIndexList(RW, clusterCount×32, 灯光索引列表)。
// 切片边界按视空间深度对数划分; 视深 → NDC z 用与相机投影一致的 0..1 映射
// (z_ndc = f/(f-n) × (1 - n/z_view), 与 infra::Matrix::perspective 一致),
// 角点经 InvViewProj 重建世界 AABB(含 proj 的 Y 翻转, 与几何路径同约定)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;    // near, far, width, height
    float4   FrameParams;   // frameIndex, time, shadowEnabled, ShadowMapSize
    float4   Ambient;       // rgb, pad
    float4   PostProcess[4]; // 后处理数值段(64B, W6 占位; M3 填语义); 192B → 256B
    float4x4 PrevViewProj;   // #10 TAA: 上一帧抖动后 VP
    float4   JitterParams;   // xy = 本帧 NDC 抖动, zw = 上帧
    float4   PadTail;
    float4   FogParams[2];  // #11 雾: [0]={color,density}, [1]={heightFalloff,start,end,enabled}
    float4   SsrParams;      // #12 SSR: {步长, 步数, 强度, 细化步数}
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // xyz = dir/pos, w = Type(0 方向, 1 点)
    float4     DirOrPos2;          // 聚光方向 / 矩形边 Lx
    float4     DirOrPos3;          // 矩形边 Ly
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

[[vk::binding(4, 1)]] RWStructuredBuffer<uint> ClusterOffsets : register(u4);
[[vk::binding(5, 1)]] RWStructuredBuffer<uint> LightIndexList : register(u5);

static const uint CLUSTER_TILE_SIZE            = 16;
static const uint CLUSTER_SLICE_COUNT          = 64;
static const uint CLUSTER_MAX_LIGHTS           = 32;

[numthreads(64, 1, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    uint Width  = max(uint(Frame.ViewParams.z), 1u);
    uint Height = max(uint(Frame.ViewParams.w), 1u);
    uint TilesX = (Width  + CLUSTER_TILE_SIZE - 1u) / CLUSTER_TILE_SIZE;
    uint TilesY = (Height + CLUSTER_TILE_SIZE - 1u) / CLUSTER_TILE_SIZE;
    uint ClusterIndex = Dtid.x;
    uint ClusterCount = TilesX * TilesY * CLUSTER_SLICE_COUNT;
    if (ClusterIndex >= ClusterCount)
    {
        return;
    }

    // 解包 cluster 索引(与 scene_unlit.frag 的编码一致: (slice×TilesY+ty)×TilesX+tx)。
    uint Slice  = ClusterIndex / (TilesX * TilesY);
    uint Rem    = ClusterIndex % (TilesX * TilesY);
    uint TileY  = Rem / TilesX;
    uint TileX  = Rem % TilesX;

    float Near = max(Frame.ViewParams.x, 1e-4f);
    float Far  = max(Frame.ViewParams.y, Near + 1e-3f);

    // 切片视深边界(对数划分)。
    float Z0 = Near * pow(Far / Near, float(Slice)             / float(CLUSTER_SLICE_COUNT));
    float Z1 = Near * pow(Far / Near, float(Slice + 1u)        / float(CLUSTER_SLICE_COUNT));

    // 视深 → NDC z(标准透视, Vulkan 0..1)。
    float DepthScale = Far / (Far - Near);
    float NdcZ0 = DepthScale * (1.0 - Near / Z0);
    float NdcZ1 = DepthScale * (1.0 - Near / Z1);

    // tile 像素范围 → NDC xy(Vulkan 视口原点左上、y 向下; 与 proj 的 Y 翻转一致)。
    float NdcX0 = (float(TileX * CLUSTER_TILE_SIZE)             / float(Width))  * 2.0 - 1.0;
    float NdcX1 = (float((TileX + 1u) * CLUSTER_TILE_SIZE)      / float(Width))  * 2.0 - 1.0;
    float NdcY0 = (float(TileY * CLUSTER_TILE_SIZE)             / float(Height)) * 2.0 - 1.0;
    float NdcY1 = (float((TileY + 1u) * CLUSTER_TILE_SIZE)      / float(Height)) * 2.0 - 1.0;

    // 8 角点 → 世界 AABB(经 InvViewProj; 保守正确)。
    float3 AabbMin = float3(1.0e30,  1.0e30,  1.0e30);
    float3 AabbMax = float3(-1.0e30, -1.0e30, -1.0e30);
    [unroll]
    for (uint C = 0; C < 8; ++C)
    {
        float3 Ndc = float3(
            (C & 1u) ? NdcX1 : NdcX0,
            (C & 2u) ? NdcY1 : NdcY0,
            (C & 4u) ? NdcZ1 : NdcZ0);
        float4 World = mul(Frame.InvViewProj, float4(Ndc, 1.0));
        World.xyz /= max(World.w, 1e-8f);
        AabbMin = min(AabbMin, World.xyz);
        AabbMax = max(AabbMax, World.xyz);
    }

    // 点光球 vs cluster AABB(最近点 clamp)。方向光不进 cluster(片元全遍历)。
    // 聚光/面光 v1 按点光近似(ConeParams 后续里程碑)。
    uint Count = 0;
    uint Base  = ClusterIndex * CLUSTER_MAX_LIGHTS;
    [loop]
    for (uint I = 0; I < Lights.Count; ++I)
    {
        SceneLightEntry L = Lights.Lights[I];
        if (L.DirOrPos.w < 0.5)
        {
            continue;   // 方向光
        }
        float Range = L.ColorIntensity.w;
        if (Range <= 0.0)
        {
            continue;
        }
        float3 P       = L.DirOrPos.xyz;
        float3 Closest = clamp(P, AabbMin, AabbMax);
        float3 D       = P - Closest;
        if (dot(D, D) > Range * Range)
        {
            continue;
        }
        if (Count < CLUSTER_MAX_LIGHTS)
        {
            LightIndexList[Base + Count] = I;
            ++Count;
        }
    }
    ClusterOffsets[ClusterIndex] = Count;
}
