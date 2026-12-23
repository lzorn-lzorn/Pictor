// scene_unlit.vert.hlsl — 场景网格顶点阶段(B2: 实例 SSBO + GPU 剔除 indirect)。
// 输入: location0 = float3 位置, location1 = float3 法线, location2 = float4 颜色。
// Set0/Binding0 = 帧级 UBO(视图投影/相机/环境, 256B);
// Set0/Binding1 = 灯光数组 UBO(7184B, 阴影光 VP 取 Lights[ShadowLightIndex],
//                 完整列主序 float4x4 —— 与 SceneShaderLayout.hpp 契约一致);
// Set1/Binding0 = 实例数据 SSBO(RO, 112B/实例): Model 列主序 + BaseColor +
//                 CenterRadius + Misc; 索引 = SV_InstanceID(= args.firstInstance,
//                 instanceCount 恒 1 → 恒等于间接绘制的 firstInstance)。
// 输出: Normal、Color、WorldPos(TEXCOORD1)、LightClip(阴影光裁剪空间, TEXCOORD2)。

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

struct SceneInstanceData
{
    // 显式 4 列 float4(列主序), 不用 float4x4: DXC 对"结构化缓冲中的矩阵"
    // 存在对齐/代码生成差异, 曾导致 VS 读到的 Model 错位(实例 0 读到
    // BaseColor/索引数据); 手动按列乘等价于 mul(Matrix, v)。
    float4 Model0;          // 列 0
    float4 Model1;          // 列 1
    float4 Model2;          // 列 2
    float4 Model3;          // 列 3(含平移)
    float4 BaseColor;
    float4 CenterRadius;  // xyz = 世界 AABB 中心, w = 半径
    uint4  Misc;          // x = mesh 注册表槽位, y = castShadow, z/w pad
};

[[vk::binding(0, 1)]] StructuredBuffer<SceneInstanceData> Instances : register(t0);

struct VSInput
{
    float3 Position : ATTRIBUTE0;
    float3 Normal   : ATTRIBUTE1;
    float4 Color    : ATTRIBUTE2;
    float2 UV       : ATTRIBUTE3;
};

struct VSOutput
{
    float4 Position  : SV_Position;
    float3 Normal    : NORMAL0;
    float4 Color     : COLOR0;
    float3 WorldPos  : TEXCOORD1;
    float4 LightClip : TEXCOORD2;
    float2 UV        : TEXCOORD3;
};

VSOutput main(VSInput Input, uint InstanceId : SV_InstanceID)
{
    VSOutput Out;
    // 间接绘制 instanceCount=1 → SV_InstanceID = args.firstInstance(实例 SSBO 槽)。
    // CPU 直绘路径(非索引网格)以 FirstInstance = 槽位号驱动同一读取。
    SceneInstanceData Instance = Instances[InstanceId];
    float4 P = float4(Input.Position, 1.0);
    // World = Model × P(列主序: World = Σ ModelCol_i × P[i])。
    float4 World = Instance.Model0 * P.x + Instance.Model1 * P.y
                 + Instance.Model2 * P.z + Instance.Model3 * P.w;
    Out.Position  = mul(Frame.ViewProj, World);
    // 法线变换取左上 3×3(列主序 3×3 的列 = Model0..2 的 xyz)。
    // 评审修复: 变换后归一化 —— 非均匀缩放下未归一化法线会随尺度失真
    // (片元 rsqrt 归一化不能恢复"各分量被不同尺度缩放"的方向偏差);
    // 严格意义上非均匀缩放需逆转置, 但需要完整逆矩阵(逐顶点代价过高且
    // 布局无余量), 归一化覆盖纯缩放失真, 斜切(shear)仍为已知局限。
    float3 N3 = float3(Input.Normal.x, Input.Normal.y, Input.Normal.z);
    float3 TNormal = Instance.Model0.xyz * N3.x + Instance.Model1.xyz * N3.y
                   + Instance.Model2.xyz * N3.z;
    float TNormalLen = dot(TNormal, TNormal);
    Out.Normal = TNormalLen > 1e-8f ? TNormal * rsqrt(TNormalLen) : TNormal;
    Out.Color     = Input.Color * Instance.BaseColor;
    Out.WorldPos  = World.xyz;
    Out.UV        = Input.UV;
    // 阴影禁用时 ShadowLightIndex = ~0 → 钳到 63(全零条目 → LightClip = 0,
    // 片元阶段由 FrameParams.z 门控, 不会被采样)。
    uint ShadowIdx = min(Lights.ShadowLightIndex, 63u);
    Out.LightClip = mul(Lights.Lights[ShadowIdx].ShadowViewProj, World);
    return Out;
}
