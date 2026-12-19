// MeshDataTests.cpp — MeshData/SceneData 中间表示的序列化往返与拒收契约测试.

#include "TestHarness.hpp"

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>

#include <cmath>
#include <limits>
#include <string>

using namespace infra::asset;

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

TEST_CASE(MeshDataSerializeRoundtrip)
{
    MeshData const Mesh = makeTriangle();
    auto const Blob = Mesh.serialize();
    REQUIRE(Blob.has_value());

    auto const Decoded = MeshData::deserialize(*Blob);
    REQUIRE(Decoded.has_value());
    CHECK_EQ(Decoded->Vertices.size(), 3u);
    CHECK_EQ(Decoded->Indices.size(), 3u);
    CHECK_EQ(Decoded->Vertices[1].PositionX, 1.0f);
    CHECK_EQ(Decoded->Vertices[1].U, 1.0f);
    CHECK_EQ(Decoded->Bounds.Min.x(), 0.0f);
    CHECK_EQ(Decoded->Bounds.Max.y(), 1.0f);
}

TEST_CASE(MeshDataComputeBounds)
{
    MeshData Mesh;
    Mesh.Vertices = {{-1, -1, -1, 0, 0, 1, 0, 0}, {2, 1, 0.5f, 0, 0, 1, 1, 1}};
    Mesh.computeBounds();
    CHECK_EQ(Mesh.Bounds.Min.x(), -1.0f);
    CHECK_EQ(Mesh.Bounds.Max.x(), 2.0f);
    CHECK_EQ(Mesh.Bounds.Max.z(), 0.5f);

    MeshData Empty;
    Empty.computeBounds();
    CHECK(Empty.Bounds.Min == Empty.Bounds.Max);
}

TEST_CASE(MeshDataDeserializeRejectsBadMagic)
{
    std::vector<std::byte> Blob(64, std::byte{0});
    auto const Result = MeshData::deserialize(Blob);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("magic") != std::string::npos);
}

TEST_CASE(MeshDataDeserializeRejectsTruncated)
{
    MeshData const Mesh = makeTriangle();
    auto const Blob = Mesh.serialize();
    REQUIRE(Blob.has_value());

    std::vector<std::byte> Truncated(Blob->begin(), Blob->end() - 1);
    auto const Result = MeshData::deserialize(Truncated);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("size mismatch") != std::string::npos);
}

TEST_CASE(MeshDataDeserializeRejectsOutOfRangeIndex)
{
    MeshData Mesh = makeTriangle();
    Mesh.Indices[0] = 7;   // 越界(仅 3 顶点)
    auto const Blob = Mesh.serialize();
    REQUIRE(Blob.has_value());

    auto const Result = MeshData::deserialize(*Blob);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("index out of range") != std::string::npos);
}

TEST_CASE(MeshDataSerializeRejectsNonFinite)
{
    MeshData Mesh = makeTriangle();
    Mesh.Vertices[0].PositionX = std::numeric_limits<float>::quiet_NaN();
    auto const Result = Mesh.serialize();
    CHECK(!Result.has_value());
}

TEST_CASE(SceneDataSerializeRoundtrip)
{
    SceneData Scene;
    Scene.Name = "level";
    SceneObject First;
    First.Name = "ground";
    First.Mesh = makeTriangle();
    First.LocalToWorld.Position = infra::Vec3f(1.0f, 2.0f, 3.0f);
    Scene.Objects.push_back(std::move(First));

    SceneObject Second;
    Second.Name = "hero";
    Second.Mesh = makeTriangle();
    Second.LocalToWorld.Scale = infra::Vec3f(2.0f, 2.0f, 2.0f);
    Scene.Objects.push_back(std::move(Second));

    auto const Blob = Scene.serialize();
    REQUIRE(Blob.has_value());

    auto const Decoded = SceneData::deserialize(*Blob);
    REQUIRE(Decoded.has_value());
    CHECK_EQ(Decoded->Name, std::string("level"));
    CHECK_EQ(Decoded->Objects.size(), 2u);
    CHECK_EQ(Decoded->Objects[0].Name, std::string("ground"));
    CHECK_EQ(Decoded->Objects[0].LocalToWorld.Position.x(), 1.0f);
    CHECK_EQ(Decoded->Objects[0].Mesh.Vertices.size(), 3u);
    CHECK_EQ(Decoded->Objects[1].LocalToWorld.Scale.x(), 2.0f);
}

TEST_CASE(SceneDataDeserializeRejectsTruncatedMeshBlock)
{
    SceneData Scene;
    Scene.Name = "level";
    Scene.Objects.push_back({});
    Scene.Objects[0].Name = "a";
    Scene.Objects[0].Mesh = makeTriangle();
    auto const Blob = Scene.serialize();
    REQUIRE(Blob.has_value());

    // 裁掉嵌套网格块最后 1 字节: 网格长度头与内容不再一致
    std::vector<std::byte> Truncated(Blob->begin(), Blob->end() - 1);
    auto const Result = SceneData::deserialize(Truncated);
    CHECK(!Result.has_value());
}

TEST_CASE(SceneDataDeserializeRejectsBadMagic)
{
    std::vector<std::byte> Blob(16, std::byte{0});
    auto const Result = SceneData::deserialize(Blob);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("magic") != std::string::npos);
}
