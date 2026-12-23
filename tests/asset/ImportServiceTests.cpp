// ImportServiceTests.cpp — 编排服务端到端: 导入/缓存命中/设置隔离/自导入/错误路径.

#include "TestHarness.hpp"

#include <infra/asset/AssetCache.hpp>
#include <infra/asset/AssetDatabase.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>

#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

char const* TriangleObj =
    "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";

[[nodiscard]] std::string makeTempDir(char const* Name)
{
    // 系统临时目录不可写(受限沙箱/ACL)时回退到工作目录相对路径.
    std::filesystem::path Path =
        std::filesystem::temp_directory_path() / "pictor_asset_tests" / Name;
    try
    {
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    catch (std::filesystem::filesystem_error const&)
    {
        Path = std::filesystem::current_path() / "asset_tests_tmp" / Name;
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    return Path.string();
}

/** @brief 完整服务装配(翻译器 + 缓存 + 数据库 + 管线 + 限额)。 */
struct ServiceFixture {
    std::string Root;
    TranslatorRegistry Translators;
    AssetCache Cache;
    AssetDatabase Database;
    std::unique_ptr<ImportService> Service;

    explicit ServiceFixture(char const* DirName) : Root(makeTempDir(DirName))
    {
        Translators.add(std::make_unique<PasTranslator>());
        Translators.add(std::make_unique<ObjTranslator>());
        Cache.setDirectory(Root + "/cache");
        Database.setPath(Root + "/assets.db.json");
        rebuild({});
    }

    void rebuild(ResourceLimits Limits)
    {
        Service = std::make_unique<ImportService>(ImportServiceConfig{
            &Translators, &Cache, &Database, PipelineConfig::defaults(), Limits});
    }

    [[nodiscard]] ImportRequest makeRequest(char const* Name) const
    {
        ImportRequest Request;
        Request.Source = infra::url::Url::parse(Name);
        return Request;
    }

    [[nodiscard]] std::span<std::byte const> asBytes(char const* Text) const
    {
        return std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Text), std::strlen(Text));
    }
};

} // namespace

TEST_CASE(ImportServiceEndToEndObj)
{
    ServiceFixture Fixture{"e2e"};
    auto const Result = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                     Fixture.asBytes(TriangleObj));
    REQUIRE(Result.has_value());
    CHECK(Result->isOk());
    CHECK(!Result->CacheHit);
    CHECK_EQ(Result->CompletedStage, EImportStage::Commit);
    CHECK_EQ(Result->AssetValue.type(), EAssetType::Mesh);

    MeshData const* Mesh = Result->AssetValue.as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Indices.size(), 3u);
    // 管线诊断已并入
    CHECK(!Result->Diagnostics.empty());
}

TEST_CASE(ImportServiceCacheHitSkipsTranslation)
{
    ServiceFixture Fixture{"e2e"};
    auto const First = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                    Fixture.asBytes(TriangleObj));
    REQUIRE(First.has_value());

    auto const Second = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                     Fixture.asBytes(TriangleObj));
    REQUIRE(Second.has_value());
    CHECK(Second->CacheHit);
    CHECK_EQ(Second->CacheKeyValue, First->CacheKeyValue);
    CHECK_EQ(Second->AssetValue.id(), First->AssetValue.id());
    CHECK_EQ(Fixture.Service->translateCount(), 1u);   // 翻译只发生一次
    CHECK_EQ(Fixture.Service->cacheHitCount(), 1u);
}

TEST_CASE(ImportServiceSettingsChangeProducesDifferentKey)
{
    ServiceFixture Fixture{"e2e"};
    auto const First = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                    Fixture.asBytes(TriangleObj));
    REQUIRE(First.has_value());

    ImportRequest RequestB = Fixture.makeRequest("cube.obj");
    RequestB.Settings.Platform = "mobile";   // 不同预设 → 不同设置哈希 → 不同键
    auto const Second = Fixture.Service->importBytes(RequestB, Fixture.asBytes(TriangleObj));
    REQUIRE(Second.has_value());
    CHECK(!Second->CacheHit);
    CHECK(Second->CacheKeyValue != First->CacheKeyValue);
    CHECK_EQ(Fixture.Service->translateCount(), 2u);
}

TEST_CASE(ImportServiceSourceChangeInvalidatesCache)
{
    ServiceFixture Fixture{"e2e"};
    char const* TriangleB =
        "v 0 0 0\nv 2 0 0\nv 0 2 0\nf 1 2 3\n";   // 不同内容, 同 Url
    auto const First = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                    Fixture.asBytes(TriangleObj));
    REQUIRE(First.has_value());
    auto const Second = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                     Fixture.asBytes(TriangleB));
    REQUIRE(Second.has_value());
    CHECK(!Second->CacheHit);
    CHECK(Second->CacheKeyValue != First->CacheKeyValue);
}

TEST_CASE(ImportServiceNoTranslatorFails)
{
    ServiceFixture Fixture{"e2e"};
    auto const Result = Fixture.Service->importBytes(Fixture.makeRequest("hero.fbx"),
                                                     Fixture.asBytes("dummy"));
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::NoTranslator);
    CHECK_EQ(Result.error().Stage, EImportStage::Probe);
}

TEST_CASE(ImportServiceSourceLimitEnforced)
{
    ServiceFixture Fixture{"e2e"};
    Fixture.rebuild(ResourceLimits{.MaxSourceBytes = 8});
    auto const Result = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                     Fixture.asBytes(TriangleObj));
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::LimitExceeded);
}

TEST_CASE(ImportServiceSelfImportRoundtrip)
{
    ServiceFixture Fixture{"e2e"};
    // ① 导入 OBJ → Mesh 资产 → pack 为 PAS1 字节
    auto const Imported = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                       Fixture.asBytes(TriangleObj));
    REQUIRE(Imported.has_value());
    auto const Packed = Imported->AssetValue.pack();
    REQUIRE(Packed.has_value());

    // ② 引擎自导入: PAS1 字节经 PasTranslator 还原同一资产(类型/身份/字节)
    auto const SelfImported = Fixture.Service->importBytes(Fixture.makeRequest("cube.pas"), *Packed);
    REQUIRE(SelfImported.has_value());
    CHECK(SelfImported->isOk());
    CHECK_EQ(SelfImported->AssetValue.type(), EAssetType::Mesh);
    CHECK_EQ(SelfImported->AssetValue.id(), Imported->AssetValue.id());
    CHECK_EQ(SelfImported->AssetValue.payloadHash(), Imported->AssetValue.payloadHash());

    MeshData const* Mesh = SelfImported->AssetValue.as<MeshData>();
    REQUIRE(Mesh != nullptr);
    CHECK_EQ(Mesh->Indices.size(), 3u);
}

TEST_CASE(ImportServiceSelfImportRejectsCorrupt)
{
    ServiceFixture Fixture{"e2e"};
    auto const Imported = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                       Fixture.asBytes(TriangleObj));
    REQUIRE(Imported.has_value());
    auto const Packed = Imported->AssetValue.pack();
    REQUIRE(Packed.has_value());

    std::vector<std::byte> Corrupted = *Packed;
    Corrupted.back() = static_cast<std::byte>(
        std::to_integer<uint8_t>(Corrupted.back()) ^ 0xFFu);
    auto const Result = Fixture.Service->importBytes(Fixture.makeRequest("cube.pas"), Corrupted);
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
}

TEST_CASE(ImportServiceDatabasePersistsAcrossServices)
{
    std::string const Root = makeTempDir("persist_shared");
    {
        ServiceFixture Fixture{"persist_scratch"};   // 独立草稿目录, 不触碰 persist_shared
        Fixture.Cache.setDirectory(Root + "/cache");
        Fixture.Database.setPath(Root + "/assets.db.json");
        auto const Result = Fixture.Service->importBytes(Fixture.makeRequest("cube.obj"),
                                                         Fixture.asBytes(TriangleObj));
        REQUIRE(Result.has_value());
        auto const Saved = Fixture.Database.save();
        REQUIRE(Saved.has_value());
    }
    // 新装配(同目录): 数据库命中 → 缓存命中, 翻译计数为 0
    ServiceFixture Second{"persist_b"};
    Second.Cache.setDirectory(Root + "/cache");
    Second.Database.setPath(Root + "/assets.db.json");
    auto const Loaded = Second.Database.load();
    REQUIRE(Loaded.has_value());
    CHECK_EQ(Second.Database.size(), 1u);

    auto const Result = Second.Service->importBytes(Second.makeRequest("cube.obj"),
                                                    Second.asBytes(TriangleObj));
    REQUIRE(Result.has_value());
    CHECK(Result->CacheHit);
    CHECK_EQ(Second.Service->translateCount(), 0u);
}
