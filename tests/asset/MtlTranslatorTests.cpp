// ============================================================================
// MtlTranslatorTests.cpp — MTL 材质库 IR/翻译器契约测试
// ============================================================================
// 覆盖: PMT1 序列化往返与拒收路径 / MTL 文本翻译(路径归一 + 依赖登记 +
// 数值解析)/ 端到端 ImportService 导入 + 解码 / usemtl 材质分组。

#include "TestHarness.hpp"

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/asset/material/MtlData.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/scene/SceneData.hpp>
#include <infra/asset/translators/MtlTranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace infra::asset;

namespace {

std::vector<std::byte> ToBytes(std::string_view Text)
{
    std::vector<std::byte> Bytes(Text.size());
    for (size_t I = 0; I < Text.size(); ++I) {
        Bytes[I] = static_cast<std::byte>(Text[I]);
    }
    return Bytes;
}

} // namespace

TEST_CASE(MtlDataRoundTrip)
{
    MtlData Data;
    Data.Name = "sponza";
    MtlMaterial Material;
    Material.Name = "bricks";
    Material.Ka = {0.5f, 0.5f, 0.5f};
    Material.Kd = {0.588f, 0.588f, 0.588f};
    Material.d = 0.75f;
    Material.MapKd = "textures/spnza_bricks_a_diff.png";
    Material.MapBump = "textures/spnza_bricks_a_bump.png";
    Data.Materials.push_back(Material);

    auto Blob = Data.serialize();
    CHECK(Blob.has_value());
    std::printf("       [blob size] %zu\n", Blob->size());
    auto Round = MtlData::deserialize(*Blob);
    if (!Round) {
        std::printf("       [roundtrip error] %s\n", Round.error().c_str());
    }
    CHECK(Round.has_value());
    CHECK_EQ(Round->Name, "sponza");
    CHECK_EQ(Round->Materials.size(), size_t{1});
    CHECK_EQ(Round->Materials[0].Name, "bricks");
    CHECK_EQ(Round->Materials[0].MapKd, "textures/spnza_bricks_a_diff.png");
    CHECK_EQ(Round->Materials[0].d, 0.75f);
    CHECK(Round->find("bricks") != nullptr);
    CHECK(Round->find("missing") == nullptr);
}

TEST_CASE(MtlDeserializeRejectsBadMagic)
{
    auto Bad = MtlData::deserialize(ToBytes("NOTMTL1"));
    CHECK(!Bad.has_value());
}

TEST_CASE(MtlTranslatorParsesBasicFile)
{
    std::string const Text =
        "newmtl leaf\n"
        "Ns 10.0000\n"
        "Ka 0.5 0.5 0.5\n"
        "Kd 0.5880 0.5880 0.5880\n"
        "d 1.0000\n"
        "illum 2\n"
        "map_Kd textures\\sponza_thorn_diff.png\n"
        "map_d textures\\sponza_thorn_mask.png\n"
        "bump textures\\sponza_thorn_ddn.png\n";
    auto Bytes = ToBytes(Text);

    TranslatorRegistry Registry;
    Registry.add(std::make_unique<MtlTranslator>());
    ImportService Service(ImportServiceConfig{&Registry, nullptr, nullptr, PipelineConfig::defaults(), {}});

    ImportRequest Request;
    Request.Source = infra::url::Url::fromFile("assets/models/sponza.mtl");
    auto Result = Service.importBytes(Request, Bytes);
    CHECK(Result.has_value());
    auto const* Data = Result->AssetValue.as<MtlData>();
    CHECK(Data != nullptr);
    if (!Data) {
        return;
    }
    CHECK_EQ(Data->Materials.size(), size_t{1});
    CHECK_EQ(Data->Materials[0].Name, "leaf");
    CHECK_EQ(Data->Materials[0].MapKd, "textures/sponza_thorn_diff.png");   // '\\' → '/'
    CHECK_EQ(Data->Materials[0].MapBump, "textures/sponza_thorn_ddn.png");
    CHECK_EQ(Data->Materials[0].Ka[0], 0.5f);
    CHECK_EQ(Data->Materials[0].Illum, 2u);
    // 依赖登记: 三张贴图
    CHECK_EQ(Result->AssetValue.dependencies().size(), size_t{3});
}

TEST_CASE(MtlTranslatorMultipleMaterials)
{
    std::string const Text =
        "newmtl a\nKd 1 1 1\n"
        "newmtl b\nKd 0 0 0\n";
    auto Bytes = ToBytes(Text);
    TranslatorRegistry Registry;
    Registry.add(std::make_unique<MtlTranslator>());
    ImportService Service(ImportServiceConfig{&Registry, nullptr, nullptr, PipelineConfig::defaults(), {}});
    ImportRequest Request;
    Request.Source = infra::url::Url::fromFile("assets/models/test.mtl");
    auto Result = Service.importBytes(Request, Bytes);
    CHECK(Result.has_value());
    auto const* Data = Result->AssetValue.as<MtlData>();
    CHECK(Data != nullptr);
    if (!Data) {
        return;
    }
    CHECK_EQ(Data->Materials.size(), size_t{2});
    CHECK_EQ(Data->Materials[1].Kd[0], 0.0f);
}

TEST_CASE(ObjUsemtlGroupingProducesMaterialObjects)
{
    std::string const Text =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "usemtl a\n"
        "f 1 2 3\n"
        "usemtl b\n"
        "f 1 2 3\n"
        "usemtl a\n"
        "f 1 2 3\n";
    auto Bytes = ToBytes(Text);
    TranslatorRegistry Registry;
    Registry.add(std::make_unique<ObjTranslator>());
    ImportService Service(ImportServiceConfig{&Registry, nullptr, nullptr, PipelineConfig::defaults(), {}});
    ImportRequest Request;
    Request.Source = infra::url::Url::fromFile("assets/models/test.obj");
    auto Result = Service.importBytes(Request, Bytes);
    CHECK(Result.has_value());
    auto const* Scene = Result->AssetValue.as<SceneData>();
    CHECK(Scene != nullptr);
    if (!Scene) {
        return;
    }
    CHECK_EQ(Scene->Objects.size(), size_t{2});   // 材质分组: a / b(去重合并)
    bool HasA = false, HasB = false;
    for (auto const& Object : Scene->Objects) {
        HasA = HasA || Object.Name == "a";
        HasB = HasB || Object.Name == "b";
    }
    CHECK(HasA);
    CHECK(HasB);
}

TEST_CASE(ObjExplicitGroupsStillWinWithoutUsemtl)
{
    std::string const Text =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "g one\nf 1 2 3\n"
        "g two\nf 1 2 3\n";
    auto Bytes = ToBytes(Text);
    TranslatorRegistry Registry;
    Registry.add(std::make_unique<ObjTranslator>());
    ImportService Service(ImportServiceConfig{&Registry, nullptr, nullptr, PipelineConfig::defaults(), {}});
    ImportRequest Request;
    Request.Source = infra::url::Url::fromFile("assets/models/test2.obj");
    auto Result = Service.importBytes(Request, Bytes);
    CHECK(Result.has_value());
    auto const* Scene = Result->AssetValue.as<SceneData>();
    CHECK(Scene != nullptr);
    if (!Scene) {
        return;
    }
    CHECK_EQ(Scene->Objects.size(), size_t{2});
}
