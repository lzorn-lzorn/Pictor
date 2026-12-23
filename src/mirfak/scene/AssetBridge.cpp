// ============================================================================
// AssetBridge.cpp — 资产 IR → mirfak 场景网格的桥接实现
// ============================================================================

#include <mirfak/scene/AssetBridge.hpp>

#include <cstddef>
#include <span>
#include <unordered_map>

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
        // v2 布局含 UV: MeshVertex.U/V 直通映射(无 UV 资产为 0)。
        OutVertex.U = Vertex.U;
        OutVertex.V = Vertex.V;
        // v1 无材质系统时顶点色置白; 材质色由 MeshComponent::BaseColor/材质参数提供。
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

    // 评审修复(L5): 共享网格去重。同一 MeshData 被多个 SceneObject 引用时
    // (实例化常见), 逐对象各自转换是 O(对象数 × 顶点数) 的重复 CPU 工作。
    // 以 MeshData::serialize(PMS1, 确定性字节)的 FNV-1a 64 位哈希为键缓存
    // 转换结果: 相同网格只转换一次, 后续 Item 复用同一转换副本
    // (ImportedMeshItem::Mesh 为值语义 → 逐 Item 拷贝同一内容, 与上传拷贝
    // 成本相同, 但省去逐对象重复转换; 64 位哈希碰撞概率可忽略, 且碰撞
    // 后果仅"漏去重一次", 不会产生错误数据)。
    std::unordered_map<uint64_t, PrimitiveMesh> Cache;
    Cache.reserve(Scene.Objects.size());
    auto Fnv1a = [](std::span<std::byte const> Bytes) -> uint64_t {
        constexpr uint64_t OffsetBasis = 14695981039346656037ull;
        constexpr uint64_t Prime = 1099511628211ull;
        uint64_t Hash = OffsetBasis;
        for (std::byte const Byte : Bytes) {
            Hash = (Hash ^ static_cast<uint64_t>(Byte)) * Prime;
        }
        return Hash;
    };

    for (infra::asset::SceneObject const& Object : Scene.Objects) {
        ImportedMeshItem Item;
        Item.LocalToWorld = Object.LocalToWorld;
        auto Serialized = Object.Mesh.serialize();
        if (Serialized) {
            uint64_t const Key = Fnv1a(*Serialized);
            auto const [It, Inserted] = Cache.try_emplace(Key);
            if (Inserted) {
                It->second = fromMeshData(Object.Mesh); // 首个引用: 转换一次
            }
            Item.Mesh = It->second;                     // 复用同一转换副本
        }
        else {
            // 序列化失败(异常输入): 不参与去重, 直接转换兜底。
            Item.Mesh = fromMeshData(Object.Mesh);
        }
        Out.Items.push_back(std::move(Item));
    }
    return Out;
}

} // namespace pictor::mirfak::scene
