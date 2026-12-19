// AssetBridgeTests.cpp — 资产 IR → mirfak 场景网格桥接的契约测试.

#include "TestHarness.hpp"

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <mirfak/scene/AssetBridge.hpp>

using namespace infra::asset;
using namespace pictor::mirfak::scene;

namespace {

[[nodiscard]] MeshData makeTriangle()
{
    MeshData Mesh;
    Mesh.Vertices = {
        {0, 0, 0, 0, 0, 1, 0, 0},
        {1, 0, 0, 0, 0, 1, 1, 0},
        {0, 1, 0, 0, 0, 1, 0, 1},
    };
    Mesh.Indices = {0, 1, 2};
    Mesh.computeBounds();
    return Mesh;
}

} // namespace

TEST_CASE(BridgeMeshDataToPrimitiveMesh)
{
    MeshData const Source = makeTriangle();
    PrimitiveMesh const Mesh = fromMeshData(Source);

    CHECK_EQ(Mesh.Vertices.size(), 3u);
    CHECK_EQ(Mesh.Indices.size(), 3u);
    CHECK_EQ(Mesh.Vertices[0].PositionX, 0.0f);
    CHECK_EQ(Mesh.Vertices[0].NormalZ, 1.0f);
    CHECK_EQ(Mesh.Vertices[0].R, 1.0f);   // v1 布局无 UV: 顶点色置白
    CHECK_EQ(Mesh.Bounds.Min.x(), 0.0f);
    CHECK_EQ(Mesh.Bounds.Max.y(), 1.0f);
    CHECK(Mesh.Indices == Source.Indices);
}

TEST_CASE(BridgeSceneDataToMeshSet)
{
    SceneData Scene;
    Scene.Name = "level";
    SceneObject First;
    First.Name = "a";
    First.Mesh = makeTriangle();
    First.LocalToWorld.Position = infra::Vec3f(1.0f, 0.0f, 0.0f);
    Scene.Objects.push_back(std::move(First));
    SceneObject Second;
    Second.Name = "b";
    Second.Mesh = makeTriangle();
    Second.LocalToWorld.Position = infra::Vec3f(0.0f, 0.0f, 5.0f);
    Scene.Objects.push_back(std::move(Second));

    ImportedMeshSet const Set = fromSceneData(Scene);
    CHECK_EQ(Set.Items.size(), 2u);
    CHECK_EQ(Set.Items[0].LocalToWorld.Position.x(), 1.0f);
    CHECK_EQ(Set.Items[1].LocalToWorld.Position.z(), 5.0f);
    CHECK_EQ(Set.Items[0].Mesh.Vertices.size(), 3u);
    CHECK_EQ(Set.Items[1].Mesh.Indices.size(), 3u);
}
