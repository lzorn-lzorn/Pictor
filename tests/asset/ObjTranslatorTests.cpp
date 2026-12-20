// ObjTranslatorTests.cpp — OBJ 翻译器的语法/策略/限额/诊断契约测试.

#include "TestHarness.hpp"

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

/** @brief 便捷: 组装最小服务上下文直接调翻译器(绕过 ImportService)。 */
struct TranslatorFixture {
    TranslatorRegistry Registry;
    ResourceLimits Limits{};
    ImportSettings Settings{};
    std::vector<std::string> Diagnostics;

    TranslatorFixture() { Registry.add(std::make_unique<ObjTranslator>()); }

    std::expected<Asset, ImportError> translate(std::string_view Text, char const* Name = "test.obj")
    {
        Diagnostics.clear();
        infra::url::Url const Source = infra::url::Url::parse(Name);
        std::span<std::byte const> const Bytes(
            reinterpret_cast<std::byte const*>(Text.data()), Text.size());
        ITranslator* const Translator = Registry.findFor(Source, Bytes.first(0));
        if (!Translator) {
            return std::unexpected(makeImportError(
                EImportErrorCode::NoTranslator, EImportStage::Probe, "no translator"));
        }
        TranslateContext Context{Settings, Limits, {}, Diagnostics};
        auto Result = Translator->translate(Source, Bytes, Context);
        if (!Result) {
            std::fprintf(stderr, "[obj] translate failed: %s\n", Result.error().Message.c_str());
            for (std::string const& Diagnostic : Diagnostics) {
                std::fprintf(stderr, "[obj]   diag: %s\n", Diagnostic.c_str());
            }
        }
        return Result;
    }
};

/** @brief 单三角形(带 vn/vt): 期望 3 顶点 3 索引。 */
char const* TriangleWithAttributes =
    "# 注释行\n"
    "v 0 0 0\n"
    "v 1 0 0\n"
    "v 0 1 0\n"
    "vn 0 0 1\n"
    "vt 0 0\n"
    "vt 1 0\n"
    "vt 0 1\n"
    "f 1/1/1 2/2/1 3/3/1\n";

} // namespace

TEST_CASE(ObjSingleObjectProducesMesh)
{
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(TriangleWithAttributes);
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->type(), EAssetType::Mesh);

    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Vertices.size(), 3u);
    CHECK_EQ(Mesh->Indices.size(), 3u);
    CHECK_EQ(Mesh->Vertices[0].NormalZ, 1.0f);
    CHECK_EQ(Mesh->Vertices[0].U, 0.0f);
    CHECK_EQ(Mesh->Vertices[1].U, 1.0f);
}

TEST_CASE(ObjMultipleObjectsProduceScene)
{
    char const* Text =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "o first\nf 1 2 3\n"
        "o second\nf 1 2 3\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->type(), EAssetType::Scene);

    SceneData const* Scene = Result->as<SceneData>();
    REQUIRE(Scene != nullptr);
    CHECK_EQ(Scene->Objects.size(), 2u);
    CHECK_EQ(Scene->Objects[0].Name, std::string("first"));
    CHECK_EQ(Scene->Objects[1].Name, std::string("second"));
    CHECK_EQ(Scene->Objects[0].Mesh.Vertices.size(), 3u);
    CHECK_EQ(Scene->Objects[1].Mesh.Vertices.size(), 3u);
}

TEST_CASE(ObjMissingNormalsUsesFlatShading)
{
    // 无 vn: 三角形平面法线 = +Z(绕序 CCW), 三个角点共享同一法线值
    char const* Text = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());

    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Vertices.size(), 3u);
    for (MeshVertex const& Vertex : Mesh->Vertices) {
        CHECK(Vertex.NormalX == 0.0f);
        CHECK(Vertex.NormalY == 0.0f);
        CHECK(Vertex.NormalZ == 1.0f);
    }
}

TEST_CASE(ObjNegativeIndicesResolveRelative)
{
    // 负索引: 相对当前已定义顶点数(第 3 行 f 时已有 3 个顶点)
    char const* Text = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf -3 -2 -1\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());

    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Indices.size(), 3u);
    CHECK_EQ(Mesh->Indices[0], 0u);
    CHECK_EQ(Mesh->Indices[1], 1u);
    CHECK_EQ(Mesh->Indices[2], 2u);
}

TEST_CASE(ObjQuadIsFanTriangulated)
{
    // 四边形: 期望 2 个三角形(4 顶点, 6 索引)
    char const* Text = "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());

    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Vertices.size(), 4u);
    CHECK_EQ(Mesh->Indices.size(), 6u);
}

TEST_CASE(ObjOutOfRangeIndexSkipsFaceWithDiagnostic)
{
    char const* Text = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 9\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    CHECK(!Result.has_value());   // 全部面被跳过 → 无几何 → 失败
    CHECK(!Fixture.Diagnostics.empty());
    CHECK(Fixture.Diagnostics[0].find("越界") != std::string::npos);
}

TEST_CASE(ObjDegenerateTriangleIsSkipped)
{
    char const* Text = "v 0 0 0\nv 0 0 0\nv 1 0 0\nf 1 2 3\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    CHECK(!Result.has_value());
    CHECK(!Fixture.Diagnostics.empty());
}

TEST_CASE(ObjNoFacesFails)
{
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate("v 0 0 0\nv 1 0 0\n");
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
}

TEST_CASE(ObjVertexLimitEnforced)
{
    TranslatorFixture Fixture;
    Fixture.Limits.MaxMeshVertices = 3;
    char const* Text = "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\nf 1 2 3\nf 1 3 4\n";
    auto const Result = Fixture.translate(Text);
    // 第 4 个 v 被拒(诊断"上限"); f 1 3 4 引用越界被跳过; 剩 1 个有效三角形
    REQUIRE(Result.has_value());
    CHECK(!Fixture.Diagnostics.empty());
    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Vertices.size(), 3u);
    CHECK_EQ(Mesh->Indices.size(), 3u);
}

TEST_CASE(ObjFaceVertexLimitEnforced)
{
    TranslatorFixture Fixture;
    Fixture.Limits.MaxFaceVertices = 3;
    char const* Text = "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n";
    auto const Result = Fixture.translate(Text);
    CHECK(!Result.has_value());   // 面被跳过
    CHECK(!Fixture.Diagnostics.empty());
    CHECK(Fixture.Diagnostics[0].find("上限") != std::string::npos);
}

TEST_CASE(ObjCommentsAndBlankLinesIgnored)
{
    char const* Text =
        "\n# comment\n\nv 0 0 0 # inline comment\nv 1 0 0\nv 0 1 0\nf 1 2 3 # done\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());
    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Indices.size(), 3u);
}

TEST_CASE(ObjVertexSharingIsDeduplicated)
{
    // 两个三角形共享同一边: 4 顶点, 6 索引(共享 2 顶点)
    char const* Text =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\nf 1 2 3\nf 2 4 3\n";
    TranslatorFixture Fixture;
    auto const Result = Fixture.translate(Text);
    REQUIRE(Result.has_value());
    MeshData const* Mesh = Result->as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Vertices.size(), 4u);
    CHECK_EQ(Mesh->Indices.size(), 6u);
}

TEST_CASE(ObjDeterministicOutput)
{
    TranslatorFixture First;
    TranslatorFixture Second;
    auto const A = First.translate(TriangleWithAttributes);
    auto const B = Second.translate(TriangleWithAttributes);
    REQUIRE(A.has_value());
    REQUIRE(B.has_value());
    CHECK_EQ(A->payloadHash(), B->payloadHash());
}

TEST_CASE(ObjExtensionCaseInsensitive)
{
    infra::url::Url const Upper = infra::url::Url::parse("MODEL.OBJ");
    TranslatorRegistry Registry;
    Registry.add(std::make_unique<ObjTranslator>());
    std::byte Dummy{};
    CHECK(Registry.findFor(Upper, std::span<std::byte const>(&Dummy, 1)) != nullptr);
    CHECK(Registry.findFor(infra::url::Url::parse("model.fbx"), std::span<std::byte const>(&Dummy, 1)) == nullptr);
}
