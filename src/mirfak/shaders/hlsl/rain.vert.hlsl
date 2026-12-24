// rain.vert.hlsl — 降雨粒子顶点阶段(引擎内建; 实例化拉长四边形)
//
// 每滴雨 = 一个实例(instanced draw, SV_InstanceID 索引液滴 SSBO):
//   * 液滴存储: Set0/Binding2 = RainDrop SSBO(32B/滴: Pos + Vel);
//   * 顶点 = SV_VertexID 0..3 的四角展开(TriangleStrip), 无顶点缓冲:
//     角点沿 "右向量 × 宽度" 与 "速度方向 × 长度" 偏移, 雨丝朝速度方向
//     拉伸(拉长尾迹在片元侧做 alpha 渐变);
//   * 降雨参数: Set0/Binding1 = RainUniforms(颜色/强度/宽度/长度/开关)。
// 世界坐标经帧级 UBO Frame.ViewProj 变换(与场景管线同一布局子集)。

struct SceneFrame
{
    float4x4 ViewProj;
    float4x4 InvViewProj;
    float4   CameraPos;
    float4   ViewParams;
    float4   FrameParams;
    float4   Ambient;
    float4   PostProcess[4];
    float4x4 PrevViewProj;
    float4   JitterParams;
    float4   PadTail;
    float4   FogParams[2];
    float4   SsrParams;
};

struct RainUniforms
{
    float4 Color;        // rgb + alpha 乘数
    float4 Params;       // x = 强度(0..1), y = 丝宽(米), z = 丝长(米), w = 开关
    uint   Count;        // 有效液滴数(instanced draw 的实例数)
    uint   Pad0, Pad1, Pad2;
};

struct RainDrop
{
    float4 Pos;          // 世界位置(w 保留)
    float4 Vel;          // 世界速度(米/秒, w = 相位种子)
};

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);
[[vk::binding(1, 0)]] ConstantBuffer<RainUniforms> Rain : register(b1);
[[vk::binding(2, 0)]] StructuredBuffer<RainDrop> Drops : register(t0);

struct VSOutput
{
    float4 Position : SV_Position;
    float  Fade     : TEXCOORD0;   // 沿丝向的 alpha 渐变(尾端淡出)
};

// 角点表: (右偏移, 沿速度偏移); TriangleStrip 序 0-1-2-3。
static const float2 Corners[4] = {
    float2(-1.0, 0.0),
    float2( 1.0, 0.0),
    float2(-1.0, 1.0),
    float2( 1.0, 1.0),
};

VSOutput main(uint VertexId : SV_VertexID, uint InstanceId : SV_InstanceID)
{
    VSOutput Out;
    RainDrop Drop = Drops[InstanceId];
    float Width  = Rain.Params.y;
    float Length = Rain.Params.z;

    // 雨丝方向 = 速度方向; 右向量 = 视线 × 丝向(相机朝向雨丝时退化为
    // 世界 XZ 任取, 仅视觉影响)。
    float3 Vel = Drop.Vel.xyz;
    float VelLen = length(Vel);
    float3 Dir = VelLen > 1e-8f ? Vel / VelLen : float3(0.0, -1.0, 0.0);
    float3 ToCamera = Drop.Pos.xyz - Frame.CameraPos.xyz;
    float ToCameraLen = length(ToCamera);
    float3 ViewDir = ToCameraLen > 1e-8f ? ToCamera / ToCameraLen : float3(0.0, 0.0, -1.0);
    float3 Right = cross(ViewDir, Dir);
    float RightLen = length(Right);
    Right = RightLen > 1e-8f ? Right / RightLen : float3(1.0, 0.0, 0.0);
    float3 Up = cross(Right, Dir);   // 与丝向正交的上向量(长度 ≈ 1)

    float2 Corner = Corners[VertexId];
    float3 P = Drop.Pos.xyz + Right * (Corner.x * Width) + Up * (Corner.y * Length);
    Out.Position = mul(Frame.ViewProj, float4(P, 1.0));
    Out.Fade = 1.0 - Corner.y * 0.7;   // 尾端(速度反方向起点)淡出
    return Out;
}
