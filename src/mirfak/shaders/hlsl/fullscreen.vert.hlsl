// fullscreen.vert.hlsl — 全屏三角形(3 顶点, 无顶点缓冲), 供 blit/后处理占位。
// UV: (0,0) = 左上(采样 Vulkan 图像第 0 行)。

struct VSOutput
{
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

VSOutput main(uint VertexId : SV_VertexID)
{
    float2 P = float2((VertexId << 1) & 2, VertexId & 2);   // (0,0) (2,0) (0,2)
    VSOutput Out;
    Out.Position = float4(P * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    Out.UV = float2(P.x, 1.0 - P.y);
    return Out;
}
