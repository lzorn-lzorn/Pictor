// cull.comp.hlsl — GPU 视锥剔除(B2): 球-视锥测试 → indirect 参数压缩。
// 每线程一实例; dispatch ceil(instanceCount/64)。
// 输入:
//   Set0/Binding0 = 帧 UBO(ViewProj → Gribb-Hartmann 6 平面; 列主序约定)。
//   Set1/Binding0 = 实例数据 SSBO(RO, 112B/实例, 见 SceneShaderLayout.hpp);
//   Set1/Binding1 = per-mesh 常量 SSBO(RO, uint4/槽位 = indexCount, firstIndex,
//                   vertexOffset, indexed; MeshRegistry 共享 VB/IB 池内偏移);
//   Set1/Binding2 = DrawArgs(RW, 5×u32 × maxInstances; VkDrawIndexedIndirectCommand);
//   Set1/Binding3 = CountBuffer(RW, 1×u32; 帧首由 cull_clear 清零)。
// Push = uint4{instanceCount, 0, 0, 0}(16B)。
// 通过: slot = InterlockedAdd(CountBuffer[0], 1) → DrawArgs[slot] = {indexCount, 1,
// firstIndex, vertexOffset, instanceIndex}; 非索引网格(indexed=0)不写 args
// (几何 pass 走 CPU 直绘路径, v1)。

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

[[vk::binding(0, 0)]] ConstantBuffer<SceneFrame> Frame : register(b0);

struct SceneInstanceData
{
    float4x4 Model;         // 列主序世界矩阵
    float4   BaseColor;
    float4   CenterRadius;  // xyz = 世界 AABB 中心, w = 半径
    uint4    Misc;          // x = mesh 注册表槽位, y = castShadow, z/w pad
};

struct DrawIndexedIndirectCommand
{
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

[[vk::binding(0, 1)]] StructuredBuffer<SceneInstanceData> Instances : register(t0);
[[vk::binding(1, 1)]] StructuredBuffer<uint4> MeshConstants : register(t1);
[[vk::binding(2, 1)]] RWStructuredBuffer<DrawIndexedIndirectCommand> DrawArgs : register(u2);
[[vk::binding(3, 1)]] RWStructuredBuffer<uint> CountBuffer : register(u3);

struct CullPush
{
    uint4 Count;   // x = instanceCount
};

[[vk::push_constant]] CullPush Push;

float4 NormalizePlane(float4 Plane)
{
    float Length = length(Plane.xyz);
    return Length > 1e-8f ? Plane / Length : Plane;
}

[numthreads(64, 1, 1)]
void main(uint3 Dtid : SV_DispatchThreadID)
{
    uint InstanceIndex = Dtid.x;
    if (InstanceIndex >= Push.Count.x)
    {
        return;
    }
    // H9 材质接线: Misc.z = 1 的实例(材质化/半透明)走 CPU 直绘路径, 不参与
    // GPU 剔除压缩(避免与直绘重复)。
    if (Instances[InstanceIndex].Misc.z != 0u)
    {
        return;
    }
    uint4 Mesh = MeshConstants[Instances[InstanceIndex].Misc.x];
    if (Mesh.w == 0u)
    {
        return;   // 非索引网格: CPU 直绘路径(v1)
    }

    // Gribb-Hartmann 平面提取。矩阵列主序存储: HLSL 的 M[i] 即数学第 i 行。
    // Vulkan NDC: -w <= x,y <= w, 0 <= z <= w。
    float4 PlaneLeft   = NormalizePlane(Frame.ViewProj[3] + Frame.ViewProj[0]);
    float4 PlaneRight  = NormalizePlane(Frame.ViewProj[3] - Frame.ViewProj[0]);
    float4 PlaneBottom = NormalizePlane(Frame.ViewProj[3] + Frame.ViewProj[1]);
    float4 PlaneTop    = NormalizePlane(Frame.ViewProj[3] - Frame.ViewProj[1]);
    float4 PlaneNear   = NormalizePlane(Frame.ViewProj[2]);
    float4 PlaneFar    = NormalizePlane(Frame.ViewProj[3] - Frame.ViewProj[2]);

    float3 Center = Instances[InstanceIndex].CenterRadius.xyz;
    float  Radius = max(Instances[InstanceIndex].CenterRadius.w, 0.0f);

    // 球-视锥: dist(plane, center) >= -radius 即相交/在内部。
    bool Visible = true;
    float4 Planes[6] = { PlaneLeft, PlaneRight, PlaneBottom, PlaneTop, PlaneNear, PlaneFar };
    [unroll]
    for (uint P = 0; P < 6; ++P)
    {
        if (dot(Planes[P].xyz, Center) + Planes[P].w < -Radius)
        {
            Visible = false;
        }
    }
    if (!Visible)
    {
        return;
    }

    uint Slot = 0;
    InterlockedAdd(CountBuffer[0], 1, Slot);
    DrawArgs[Slot].indexCount    = Mesh.x;
    DrawArgs[Slot].instanceCount = 1;
    DrawArgs[Slot].firstIndex    = Mesh.y;
    DrawArgs[Slot].vertexOffset  = int(Mesh.z);
    DrawArgs[Slot].firstInstance = InstanceIndex;
}
