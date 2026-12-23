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
    float4x4 PrevViewProj;   // #10 TAA: 上一帧抖动后 VP
    float4   JitterParams;   // xy = 本帧 NDC 抖动, zw = 上帧
    float4   PadTail;
    float4   FogParams[2];  // #11 雾: [0]={color,density}, [1]={heightFalloff,start,end,enabled}
    float4   SsrParams;      // #12 SSR: {步长, 步数, 强度, 细化步数}
};

struct SceneLightEntry
{
    float4     ColorIntensity;     // rgb × 强度, w = Range
    float4     DirOrPos;           // 方向光 = dir, 点/聚/矩形 = pos, w = Type(0 dir, 1 point, 2 spot, 3 rect)
    float4     DirOrPos2;          // 聚光 = 方向 xyz; 矩形 = 边向量 Lx xyz(w = 半宽)
    float4     DirOrPos3;          // 矩形 = 边向量 Ly xyz(w = 半高)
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

// #7 CSM: set0/binding3 = 级联阴影 UBO(4 VP + 切片 + 图集参数)。
struct SceneCsm
{
    float4x4 ShadowViewProj[4];
    float4   CascadeSplits;   // xyz = 级联 1..3 的视深边界, w = near
    float4   AtlasParams;     // x = 级联数, y = 列数, z = 行数, w = 单元格纹素
};
[[vk::binding(3, 0)]] ConstantBuffer<SceneCsm> Csm : register(b3);
// #9 IBL: 环境图(binding4, 6 层 2D 数组; 生成侧 env_cubemap.comp 同约定)
// + BRDF 积分 LUT(binding5)。
[[vk::binding(4, 0)]] Texture2DArray EnvArray : register(t4);
[[vk::binding(4, 0)]] SamplerState EnvSampler : register(s4);
[[vk::binding(5, 0)]] Texture2D BrdfLut : register(t5);
[[vk::binding(5, 0)]] SamplerState BrdfSampler : register(s5);
// #13 反射探头: 数据 UBO(binding6)+ 探头数组(binding7, 每探头 6 层)。
struct SceneProbeEntry
{
    float4 Pos;               // xyz = 盒中心
    float4 HalfExtentLayer;   // xyz = 半边长, w = 数组层基址
};
struct SceneProbes
{
    uint   Count;
    uint   Pad0;
    uint   Pad1;
    uint   Pad2;
    SceneProbeEntry Probes[4];
};
[[vk::binding(6, 0)]] ConstantBuffer<SceneProbes> Probes : register(b6);
[[vk::binding(7, 0)]] Texture2DArray ProbeArray : register(t7);
[[vk::binding(7, 0)]] SamplerState ProbeSmp : register(s7);

[[vk::binding(4, 1)]] StructuredBuffer<uint> ClusterOffsets : register(t4);
[[vk::binding(5, 1)]] StructuredBuffer<uint> LightIndexList : register(t5);

// ---- H9 材质接线: set2 = 材质专用集合 ----
// UBO 变量名以 "Material" 开头(ShaderReflect 命名约定 → MaterialUboBinding/MaterialSet)。
// 布局为场景材质模型(v2): BaseColor + MetallicRoughness + Emissive + 参数。
// set2 binding1..3 = 组合图像采样器(Albedo/Normal/ORM 约定槽位, 由
// SceneRenderGraph 的固定材质集合布局契约保证; 无纹理时绑 1×1 默认图)。
struct SceneMaterial
{
    float4 BaseColor;          // rgb + a(线性能量)
    float4 MetallicRoughness;  // x = metallic, y = roughness, zw 预留
    float4 Emissive;           // rgb + 强度
    float4 Params;             // x = 纹理开关位掩码(1=Albedo, 2=Normal, 4=ORM), yzw 预留
};

[[vk::binding(0, 2)]] ConstantBuffer<SceneMaterial> Material : register(b0, space2);
[[vk::binding(1, 2)]] Texture2D AlbedoTex    : register(t1, space2);
[[vk::binding(1, 2)]] SamplerState AlbedoSampler : register(s1, space2);
[[vk::binding(2, 2)]] Texture2D NormalTex    : register(t2, space2);
[[vk::binding(2, 2)]] SamplerState NormalSampler : register(s2, space2);
[[vk::binding(3, 2)]] Texture2D OrmTex       : register(t3, space2);
[[vk::binding(3, 2)]] SamplerState OrmSampler    : register(s3, space2);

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
    float2 UV        : TEXCOORD3;
};

// 方向 → (面, 面内 UV)(与 env_cubemap.comp 的 LayerToDir 互逆; 层序
// +X,-X,+Y,-Y,+Z,-Z)。
uint DirToFaceUv(float3 D, out float2 Uv)
{
    float Ax = abs(D.x), Ay = abs(D.y), Az = abs(D.z);
    float2 P;
    uint Face;
    if (Ax >= Ay && Ax >= Az)
    {
        Face = D.x > 0.0 ? 0u : 1u;
        P = D.x > 0.0 ? float2(-D.z, -D.y) / Ax : float2(D.z, -D.y) / Ax;
    }
    else if (Ay >= Az)
    {
        Face = D.y > 0.0 ? 2u : 3u;
        P = D.y > 0.0 ? float2(D.x, D.z) / Ay : float2(D.x, -D.z) / Ay;
    }
    else
    {
        Face = D.z > 0.0 ? 4u : 5u;
        P = D.z > 0.0 ? float2(D.x, -D.y) / Az : float2(-D.x, -D.y) / Az;
    }
    Uv = P * 0.5 + 0.5;
    return Face;
}

float3 SampleEnvArray(float3 Dir, float Mip)
{
    float2 Uv;
    uint Face = DirToFaceUv(normalize(Dir), Uv);
    return EnvArray.SampleLevel(EnvSampler, float3(Uv, float(Face)), Mip).rgb;
}

// #13 视差校正: 射线与探头盒的首出口(沿 Dir 从 SurfacePos 出发)。
float3 BoxProject(float3 Dir, float3 SurfacePos, float3 BoxPos, float3 Half)
{
    float3 FirstPlane = (BoxPos - Half - SurfacePos) / max(abs(Dir), 1e-5);
    float3 SecondPlane = (BoxPos + Half - SurfacePos) / max(abs(Dir), 1e-5);
    float3 Furthest = max(FirstPlane, SecondPlane);
    float T = min(min(Furthest.x, Furthest.y), Furthest.z);
    return SurfacePos + Dir * max(T, 0.0);
}

// 探头立方图采样(视差校正方向 → 面/UV → 数组层)。
float3 SampleProbeArray(uint ProbeIdx, float3 Dir, float3 SurfacePos)
{
    SceneProbeEntry P = Probes.Probes[ProbeIdx];
    float3 Corrected = normalize(BoxProject(Dir, SurfacePos, P.Pos.xyz, P.HalfExtentLayer.xyz)
                                 - P.Pos.xyz);
    float2 Uv;
    uint Face = DirToFaceUv(Corrected, Uv);
    return ProbeArray.SampleLevel(ProbeSmp, float3(Uv, P.HalfExtentLayer.w + float(Face)), 0).rgb;
}

// PCF 3×3 深度比较阴影因子(#7 CSM): 1.0 = 全亮, 0.0 = 全暗。
// WorldPos = 世界位置; ViewZ = 视空间深度(SV_Position.w)用于级联选择;
// 图集布局: 单元格 (Col = C % GridW, Row = C / GridW), 阴影 pass 视口与
// 采样 UV 均按"正向视口 y 向下"约定(与 fix H8 的 0.5 + Ndc.y*0.5 同源)。
float SampleCsmShadow(float3 WorldPos, float ViewZ, float Bias)
{
    uint CascadeCount = uint(Csm.AtlasParams.x + 0.5);
    uint GridW = uint(Csm.AtlasParams.y + 0.5);
    uint GridH = uint(Csm.AtlasParams.z + 0.5);
    float CellTexels = max(Csm.AtlasParams.w, 1.0);

    // 级联选择(按视深与切片边界; 超出最远级联 → 不阴影)。
    uint Cascade = CascadeCount - 1u;
    [unroll]
    for (uint C = 0; C < 3; ++C)
    {
        if (C < CascadeCount - 1u && ViewZ < Csm.CascadeSplits[C])
        {
            Cascade = C;
            break;
        }
    }
    float4 Clip = mul(Csm.ShadowViewProj[Cascade], float4(WorldPos, 1.0));
    float3 Ndc = Clip.xyz / max(Clip.w, 1e-8);
    // 与阴影 pass 的单元格视口一致: 单元格内 NDC y=-1 → 顶行(v=0)。
    float2 CellUv = float2(Ndc.x * 0.5 + 0.5, 0.5 + Ndc.y * 0.5);
    if (CellUv.x < 0.0 || CellUv.x > 1.0 || CellUv.y < 0.0 || CellUv.y > 1.0)
    {
        return 1.0;   // 单元格外 → 不阴影
    }
    uint Col = Cascade % GridW;
    uint Row = Cascade / GridW;
    float2 CellPx = CellUv * CellTexels;
    // PCF 窗口钳制在单元格内(跨级联不泄漏; 采样器 border white 双保险)。
    float2 HalfWin = 1.0;
    float2 Clamped = clamp(CellPx, HalfWin + 0.5, CellTexels - 0.5 - HalfWin);
    float2 AtlasUv = (float2(Col, Row) * CellTexels + Clamped) / (CellTexels * float2(GridW, GridH));
    float Ref = Ndc.z - Bias;
    float Sum = 0.0;
    [unroll]
    for (int Y = -1; Y <= 1; ++Y)
    {
        [unroll]
        for (int X = -1; X <= 1; ++X)
        {
            Sum += ShadowMap.SampleCmpLevelZero(ShadowSampler, AtlasUv + float2(X, Y) / (CellTexels * float2(GridW, GridH)), Ref);
        }
    }
    return Sum / 9.0;
}

// ---- #5 PBR: Cook-Torrance BRDF 组件 ----
// D: GGX/Trowbridge-Reitz 法线分布。
float D_GGX(float NdH, float Roughness2)
{
    float D2 = NdH * NdH * (Roughness2 - 1.0) + 1.0;
    return Roughness2 / max(3.14159265 * D2 * D2, 1e-6);
}

// G: Schlick-GGX 单侧几何遮蔽。
float G_SchlickGGX(float NoX, float Roughness)
{
    float K = (Roughness + 1.0) * (Roughness + 1.0) / 8.0;
    return NoX / (NoX * (1.0 - K) + K);
}

// F: Schlick Fresnel。
float3 FresnelSchlick(float3 F0v, float VoH)
{
    return F0v + (1.0 - F0v) * pow(1.0 - VoH, 5.0);
}

float4 main(PSInput Input) : SV_Target
{
    // 零法线(调试线约定)→ 确定性退化为无光照(仅环境光):
    // normalize(0) 为未定义行为, 其 NaN 在不同优化路径下表现不一。
    float NLen = dot(Input.Normal, Input.Normal);
    float3 N = NLen > 1e-8f ? Input.Normal * rsqrt(NLen) : float3(0.0, 0.0, 0.0);

    // ---- H9 材质接线: 贴图采样(flag 门控; 未启用时 = 恒等值) ----
    // 注意: 三个采样必须真实参与结果 —— DXC 会剔除未消费的资源声明,
    // 反射清单将缺少对应绑定(与固定材质集合布局契约不符)。
    float4 TexAlbedo = float4(1.0, 1.0, 1.0, 1.0);
    if (Material.Params.x >= 0.5)
    {
        TexAlbedo = AlbedoTex.Sample(AlbedoSampler, Input.UV);
    }
    float3 TexNormal = float3(0.5, 0.5, 1.0);
    if (Material.Params.y >= 0.5)
    {
        TexNormal = NormalTex.Sample(NormalSampler, Input.UV).xyz;
    }
    float4 TexOrm = float4(0.0, 1.0, 0.0, 1.0);
    if (Material.Params.z >= 0.5)
    {
        TexOrm = OrmTex.Sample(OrmSampler, Input.UV);
    }

    float3 BaseColor = Input.Color.rgb * Material.BaseColor.rgb * TexAlbedo.rgb;
    float  Alpha     = Input.Color.a * Material.BaseColor.a * TexAlbedo.a;
    float  Metallic  = Material.MetallicRoughness.x;
    float  Roughness = clamp(Material.MetallicRoughness.y, 0.045, 1.0);
    float  AoTerm    = 1.0;   // ORM 的 AO 通道(#5 接入 IBL/间接光)
    if (Material.Params.z >= 0.5)
    {
        Metallic  = TexOrm.r;
        Roughness = clamp(TexOrm.g, 0.045, 1.0);
        AoTerm    = TexOrm.b;
    }

    // ---- 法线扰动: 屏幕空间导数 TBN(无顶点切线; #5 PBR 沿用) ----
    float3 Np = normalize(TexNormal * 2.0 - 1.0);
    if (Material.Params.y >= 0.5 && NLen > 1e-8f)
    {
        float3 Dpdx = ddx(Input.WorldPos);
        float3 Dpdy = ddy(Input.WorldPos);
        float2 Duvdx = ddx(Input.UV);
        float2 Duvdy = ddy(Input.UV);
        // 余切框架(跟随表面的导数基): T = normalize(Dpdx), 正交化 B。
        float3 T = normalize(Dpdx);
        float3 Nn = normalize(N);
        T = normalize(T - Nn * dot(Nn, T));
        float Det = Duvdx.x * Duvdy.y - Duvdx.y * Duvdy.x;
        float3 B = normalize((Dpdy - Dpdx * (Duvdy.x / max(abs(Duvdx.x), 1e-8f))) * (Det >= 0.0 ? 1.0 : -1.0));
        B = normalize(B - Nn * dot(Nn, B) - T * dot(T, B));
        N = normalize(Np.x * T + Np.y * B + Np.z * Nn);
    }

    float3 V = normalize(Frame.CameraPos.xyz - Input.WorldPos);
    float NoV = max(dot(N, V), 1e-4);
    float3 Lighting = Frame.Ambient.rgb;

    // ---- #5 PBR: Cook-Torrance(GGX / Smith-Schlick-GGX / Schlick Fresnel) ----
    float Roughness2 = Roughness * Roughness;
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), BaseColor, Metallic);
    float3 Specular = 0.0;

    // 阴影: 仅在启用时采样; 主方向光 = ShadowLightIndex(构建期已保证 < Count)。
    // #7 CSM: 级联选择 + 图集 PCF(WorldPos + 视深)。
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    float Shadow = 1.0;
    if (Frame.FrameParams.z > 0.5)
    {
        Shadow = SampleCsmShadow(Input.WorldPos, Input.Position.w, Lights.Lights[ShadowIdx].ConeParams.w);
    }

    if (Lights.Count == 0)
    {
        // 无灯光: 保持 v1 默认主光近似(仍走 Cook-Torrance)。
        float3 L = normalize(float3(0.3, 1.0, 0.2));
        float NoL2 = max(dot(N, L), 0.0);
        float3 H = normalize(L + V);
        float NdH = saturate(dot(N, H));
        float VoH = saturate(dot(V, H));
        float3 F = FresnelSchlick(F0, VoH);
        float D = D_GGX(NdH, Roughness2);
        float G = G_SchlickGGX(NoV, Roughness) * G_SchlickGGX(NoL2, Roughness);
        Lighting += (1.0 - F) * (1.0 - Metallic) * float3(0.6, 0.6, 0.6) * NoL2;
        Specular += F * (D * G) / max(4.0 * NoV * NoL2, 1e-5) * float3(0.6, 0.6, 0.6) * NoL2;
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
            float3 DirVec = Entry.DirOrPos.xyz;
            // 修复 L5: normalize(0) 未定义(NaN 会污染整个光照项) —— 零/退化
            // 方向退回固定下方向(与 v1 默认主光方向同族, 结果确定)。
            float DirLen = length(DirVec);
            float3 L = DirLen > 1e-8 ? DirVec / DirLen : float3(0.0, -1.0, 0.0);
            float NoL2 = max(dot(N, L), 0.0);
            float3 Contribution = Entry.ColorIntensity.rgb * NoL2;
            if (Frame.FrameParams.z > 0.5 && I == Lights.ShadowLightIndex)
            {
                Contribution *= Shadow;
            }
            float3 H = normalize(L + V);
            float NdH = saturate(dot(N, H));
            float VoH = saturate(dot(V, H));
            float3 F = FresnelSchlick(F0, VoH);
            float D = D_GGX(NdH, Roughness2);
            float G = G_SchlickGGX(NoV, Roughness) * G_SchlickGGX(NoL2, Roughness);
            Lighting += (1.0 - F) * (1.0 - Metallic) * Contribution;
            Specular += F * (D * G) / max(4.0 * NoV * NoL2, 1e-5) * Contribution;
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
            float LightType = Entry.DirOrPos.w;
            float Range = Entry.ColorIntensity.w;
            if (Range <= 0.0)
            {
                continue;
            }

            // 聚光/矩形光的代表点(点光 = 自身位置)。
            float3 LightPos = Entry.DirOrPos.xyz;
            float3 ToLight = LightPos - Input.WorldPos;
            if (LightType >= 2.5)
            {
                // ---- #6 矩形光: MRP(最代表点) ----
                // 主导方向取反射向量(镜面高光处代表点贴合反射方向), 求其与
                // 矩形平面的交点并钳制到矩形内 —— 面积光软衰减。
                float3 LDom = normalize(reflect(-V, N));
                float3 C = Entry.DirOrPos.xyz;
                float3 Lx = Entry.DirOrPos2.xyz;
                float3 Ly = Entry.DirOrPos3.xyz;
                float3 PlaneN = normalize(cross(Lx, Ly));
                float Denom = dot(LDom, PlaneN);
                float T = abs(Denom) > 1e-6 ? dot(C - Input.WorldPos, PlaneN) / Denom : 0.0;
                float3 R = Input.WorldPos + LDom * T;          // 平面交点
                float3 D2 = R - C;
                float3 Clamped = C + clamp(dot(D2, Lx) / max(dot(Lx, Lx), 1e-8), -1.0, 1.0) * Lx
                                   + clamp(dot(D2, Ly) / max(dot(Ly, Ly), 1e-8), -1.0, 1.0) * Ly;
                LightPos = Clamped;
                ToLight = LightPos - Input.WorldPos;
                // 面积光软衰减由代表点距离 + 平滑截断共同体现(MRP 经典近似)。
            }

            float Dist2 = dot(ToLight, ToLight);
            float Range2 = Range * Range;
            // 1/d² 衰减 × smooth 截断(到 Range 处平滑归零)。
            float Atten01 = clamp(1.0 - Dist2 / Range2, 0.0, 1.0);
            float Atten = (Atten01 * Atten01) / max(Dist2, 1e-4f);
            float3 L = ToLight * rsqrt(max(Dist2, 1e-12f));

            // ---- #6 聚光锥角: smoothstep(outer→inner) ----
            if (LightType >= 1.5 && LightType < 2.5)
            {
                float3 SpotDir = normalize(Entry.DirOrPos2.xyz);
                float CosAngle = dot(-L, SpotDir);
                float Inner = Entry.ConeParams.x;
                float Outer = Entry.ConeParams.y;
                float Cone = smoothstep(Outer, Inner, CosAngle);
                Atten *= Cone;
            }

            float NoL2 = max(dot(N, L), 0.0);
            float3 Contribution = Entry.ColorIntensity.rgb * (NoL2 * Atten);
            float3 H = normalize(L + V);
            float NdH = saturate(dot(N, H));
            float VoH = saturate(dot(V, H));
            float3 F = FresnelSchlick(F0, VoH);
            float D = D_GGX(NdH, Roughness2);
            float G = G_SchlickGGX(NoV, Roughness) * G_SchlickGGX(NoL2, Roughness);
            Lighting += (1.0 - F) * (1.0 - Metallic) * Contribution;
            Specular += F * (D * G) / max(4.0 * NoV * NoL2, 1e-5) * Contribution;
        }
    }

    // ---- #9 IBL(分裂和): 漫反射(粗糙 mip 卷积)+ 镜面(预滤波 mip × BRDF LUT) ----
    // #13 反射探头优先(视差校正); 无探头/盒外回落程序化环境。
    float3 Rdir = reflect(-V, N);
    float3 Irradiance;
    float3 Prefiltered;
    if (Probes.Count > 0u)
    {
        Irradiance = SampleProbeArray(0u, N, Input.WorldPos);
        Prefiltered = SampleProbeArray(0u, Rdir, Input.WorldPos);
    }
    else
    {
        Irradiance = SampleEnvArray(N, 3.0);
        Prefiltered = SampleEnvArray(Rdir, Roughness * 3.0);
    }
    float2 Lut = BrdfLut.SampleLevel(BrdfSampler, float2(NoV, Roughness), 0).rg;
    float3 KdIbl = (1.0 - F0) * (1.0 - Metallic);
    float3 IblDiffuse = BaseColor * Irradiance * KdIbl * AoTerm;
    float3 IblSpecular = Prefiltered * (F0 * Lut.x + Lut.y) * AoTerm;

    float3 Emissive = Material.Emissive.rgb * Material.Emissive.a;
    return float4(BaseColor * (Lighting + Specular) * AoTerm + Emissive + IblDiffuse + IblSpecular, Alpha);
}
