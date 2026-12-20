// PipelineTests.cpp — 管线组合与校验步骤的契约测试.

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/pipeline/ValidateMeshStep.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

[[nodiscard]] Asset makeMeshAsset(MeshData Mesh)
{
    auto Blob = Mesh.serialize();
    REQUIRE(Blob.has_value());
    return Asset::fromBytes(infra::url::Url::parse("test.mesh"), EAssetType::Mesh, *Blob);
}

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

[[nodiscard]] PipelineContext makeContext(std::vector<std::string>& Diagnostics)
{
    static ImportSettings Settings{};
    static ResourceLimits Limits{};
    return PipelineContext{Settings, Limits, Diagnostics};
}

} // namespace

TEST_CASE(PipelineValidatesMesh)
{
    Asset AssetValue = makeMeshAsset(makeTriangle());
    Pipeline PipelineValue;
    PipelineValue.setPipelineId("mesh.test");
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());

    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    REQUIRE(Result.has_value());
    CHECK(!Diagnostics.empty());
}

TEST_CASE(PipelineRejectsOutOfRangeIndices)
{
    MeshData Mesh = makeTriangle();
    Mesh.Indices[1] = 99;
    Asset AssetValue = makeMeshAsset(std::move(Mesh));

    Pipeline PipelineValue;
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());
    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::StepFailed);
    CHECK(Result.error().Message.find("index out of range") != std::string::npos);
}

TEST_CASE(PipelineRejectsNonFiniteVertices)
{
    // 构造含 NaN 的负载: 序列化合法网格后把首个顶点位置 X 覆写为 NaN 位型
    MeshData Valid = makeTriangle();
    auto Blob = Valid.serialize();
    REQUIRE(Blob.has_value());
    // 顶点区从 64 字节头开始; 首顶点 PositionX 位于 +0
    uint32_t const NanBits = 0x7FC0'0000u;
    for (size_t Index = 0; Index < 4; ++Index) {
        (*Blob)[64 + Index] = static_cast<std::byte>((NanBits >> (Index * 8)) & 0xFFu);
    }
    Asset AssetValue = Asset::fromBytes(infra::url::Url::parse("test.mesh"), EAssetType::Mesh, *Blob);

    Pipeline PipelineValue;
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());
    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::StepFailed);
    CHECK(Result.error().Message.find("non-finite") != std::string::npos);
}

TEST_CASE(PipelineRejectsEmptyMesh)
{
    MeshData Mesh;   // 空
    Asset AssetValue = makeMeshAsset(std::move(Mesh));

    Pipeline PipelineValue;
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());
    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    CHECK(!Result.has_value());
    CHECK(Result.error().Message.find("为空") != std::string::npos);
}

TEST_CASE(PipelineRejectsWrongType)
{
    Asset AssetValue = Asset::fromBytes(infra::url::Url::parse("x.bin"), EAssetType::Unknown,
                                        std::vector<std::byte>(8, std::byte{0}));
    Pipeline PipelineValue;
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());
    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    CHECK(!Result.has_value());
    CHECK(Result.error().Message.find("不适用") != std::string::npos);
}

TEST_CASE(PipelineStopsAtFirstFailure)
{
    // 计数步骤: 记录执行次数(校验步骤通过与否不影响计数)
    struct CountingStep final : IPipelineStep {
        size_t& Count;
        explicit CountingStep(size_t& InCount) : Count(InCount) {}
        [[nodiscard]] std::string_view stepId() const noexcept override { return "count"; }
        [[nodiscard]] uint32_t version() const noexcept override { return 1; }
        std::expected<void, ImportError> run(Asset&, PipelineContext const&) override
        {
            ++Count;
            return {};
        }
    };

    MeshData Mesh = makeTriangle();
    Mesh.Indices[1] = 99;
    Asset AssetValue = makeMeshAsset(std::move(Mesh));

    size_t Before = 0;
    size_t After = 0;
    Pipeline PipelineValue;
    PipelineValue.addStep(std::make_unique<CountingStep>(Before));
    PipelineValue.addStep(std::make_unique<ValidateMeshStep>());
    PipelineValue.addStep(std::make_unique<CountingStep>(After));

    std::vector<std::string> Diagnostics;
    auto const Result = PipelineValue.run(AssetValue, makeContext(Diagnostics));
    CHECK(!Result.has_value());
    CHECK_EQ(Before, 1u);   // 首步执行
    CHECK_EQ(After, 0u);    // 失败后的步骤不执行
}

TEST_CASE(PipelineContentHashDependsOnSteps)
{
    Pipeline WithValidation;
    WithValidation.addStep(std::make_unique<ValidateMeshStep>());

    Pipeline Empty;
    CHECK(WithValidation.contentHash() != Empty.contentHash());

    Pipeline Same;
    Same.addStep(std::make_unique<ValidateMeshStep>());
    CHECK_EQ(WithValidation.contentHash(), Same.contentHash());
}
