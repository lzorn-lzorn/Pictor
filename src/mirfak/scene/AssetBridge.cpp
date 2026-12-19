// ============================================================================
// AssetBridge.cpp — 资产 IR → mirfak 场景网格的桥接实现
// ============================================================================

#include <mirfak/scene/AssetBridge.hpp>

namespace pictor::mirfak::scene {

PrimitiveMesh fromMeshData(infra::asset::MeshData const& Mesh)
{
    PrimitiveMesh Out;
    Out.Vertices.reserve(Mesh.Vertices.size());
    for (infra::asset::MeshVertex const& Vertex : Mesh.Vertices) {
        VertexPositionNormalColor OutVertex;
        OutVertex.PositionX = Vertex.PositionX;
        OutVertex.PositionY = Vertex.PositionY;
        OutVertex.PositionZ = Vertex.PositionZ;
        OutVertex.NormalX = Vertex.NormalX;
        OutVertex.NormalY = Vertex.NormalY;
        OutVertex.NormalZ = Vertex.NormalZ;
        // v1 布局无 UV: 顶点色置白; UV 通道映射随布局升级补充。
        OutVertex.R = 1.0f;
        OutVertex.G = 1.0f;
        OutVertex.B = 1.0f;
        OutVertex.A = 1.0f;
        Out.Vertices.push_back(OutVertex);
    }
    Out.Indices = Mesh.Indices;
    Out.Bounds = Mesh.Bounds;
    return Out;
}

ImportedMeshSet fromSceneData(infra::asset::SceneData const& Scene)
{
    ImportedMeshSet Out;
    Out.Items.reserve(Scene.Objects.size());
    for (infra::asset::SceneObject const& Object : Scene.Objects) {
        ImportedMeshItem Item;
        Item.LocalToWorld = Object.LocalToWorld;
        Item.Mesh = fromMeshData(Object.Mesh);
        Out.Items.push_back(std::move(Item));
    }
    return Out;
}

} // namespace pictor::mirfak::scene
