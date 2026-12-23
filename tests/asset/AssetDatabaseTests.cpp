// AssetDatabaseTests.cpp — 资产注册表的存取/持久化/依赖查询契约测试.

#include "TestHarness.hpp"

#include <infra/asset/AssetDatabase.hpp>
#include <infra/functions/GId.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace infra::asset;

namespace {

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

[[nodiscard]] AssetRecord makeRecord(std::string Source, uint64_t SourceHash,
                                     std::vector<std::string> Dependencies = {})
{
    AssetRecord Record;
    Record.Id = infra::GId::makeGuid();
    Record.Source = std::move(Source);
    Record.SourceHash = SourceHash;
    Record.CacheKeyValue = SourceHash ^ 0xABCDu;
    Record.Type = EAssetType::Mesh;
    Record.TranslatorId = "obj.builtin";
    Record.TranslatorVersion = 1;
    Record.SettingsHash = 42;
    Record.Dependencies = std::move(Dependencies);
    return Record;
}

} // namespace

TEST_CASE(DatabasePutAndFind)
{
    AssetDatabase Database;
    Database.setPath("");   // 仅内存

    auto Record = makeRecord("content/a.obj", 100);
    infra::GId const Id = Record.Id;
    Database.put(Record);

    CHECK_EQ(Database.size(), 1u);
    CHECK(Database.findById(Id) != nullptr);
    CHECK(Database.findBySource("content/a.obj") != nullptr);
    CHECK(Database.findBySource("content/missing.obj") == nullptr);

    // 同 Id 覆盖
    auto Updated = makeRecord("content/a_renamed.obj", 200);
    Updated.Id = Id;
    Database.put(std::move(Updated));
    CHECK_EQ(Database.size(), 1u);
    CHECK_EQ(Database.findById(Id)->SourceHash, 200u);
}

TEST_CASE(DatabaseSaveLoadRoundtrip)
{
    std::string const Root = makeTempDir("db_roundtrip");
    std::string const Path = Root + "/assets.db.json";

    AssetDatabase Database;
    Database.setPath(Path);
    auto Record = makeRecord("content/a.obj", 100, {"content/mat.mtl"});
    Record.ImportedUnixSeconds = 1234567;
    infra::GId const Id = Record.Id;
    Database.put(std::move(Record));
    auto const Saved = Database.save();
    REQUIRE(Saved.has_value());

    AssetDatabase Loaded;
    Loaded.setPath(Path);
    auto const LoadResult = Loaded.load();
    if (!LoadResult) {
        std::fprintf(stderr, "[db] load failed: %s\n", LoadResult.error().Message.c_str());
    }
    REQUIRE(LoadResult.has_value());
    CHECK_EQ(Loaded.size(), 1u);
    AssetRecord const* Found = Loaded.findById(Id);
    REQUIRE(Found != nullptr);
    CHECK_EQ(Found->Source, std::string("content/a.obj"));
    CHECK_EQ(Found->SourceHash, 100u);
    CHECK_EQ(Found->CacheKeyValue, 100u ^ 0xABCDu);
    CHECK_EQ(Found->Type, EAssetType::Mesh);
    CHECK_EQ(Found->TranslatorId, std::string("obj.builtin"));
    CHECK_EQ(Found->TranslatorVersion, 1u);
    CHECK_EQ(Found->SettingsHash, 42u);
    CHECK_EQ(Found->Dependencies.size(), 1u);
    CHECK_EQ(Found->Dependencies[0], std::string("content/mat.mtl"));
    CHECK_EQ(Found->ImportedUnixSeconds, 1234567u);
}

TEST_CASE(DatabaseMissingFileIsEmpty)
{
    std::string const Root = makeTempDir("db_missing");
    AssetDatabase Database;
    Database.setPath(Root + "/not_there.json");
    auto const Result = Database.load();
    REQUIRE(Result.has_value());
    CHECK_EQ(Database.size(), 0u);
}

TEST_CASE(DatabaseFindDependents)
{
    AssetDatabase Database;
    Database.setPath("");

    auto Mat = makeRecord("content/mat.mtl", 1);
    infra::GId const MatId = Mat.Id;
    Database.put(std::move(Mat));

    auto Mesh = makeRecord("content/a.obj", 2, {"content/mat.mtl"});
    Database.put(std::move(Mesh));

    auto Mesh2 = makeRecord("content/b.obj", 3, {"content/mat.mtl", "content/x.obj"});
    Database.put(std::move(Mesh2));

    auto const Dependents = Database.findDependents("content/mat.mtl");
    CHECK_EQ(Dependents.size(), 2u);

    auto const None = Database.findDependents("content/none.mtl");
    CHECK_EQ(None.size(), 0u);

    auto const Single = Database.findDependents("content/x.obj");
    CHECK_EQ(Single.size(), 1u);
    CHECK_EQ(Single[0]->Source, std::string("content/b.obj"));
    CHECK(MatId.isValid());
}

TEST_CASE(DatabaseLoadRejectsWrongSchema)
{
    std::string const Root = makeTempDir("db_schema");
    std::string const Path = Root + "/assets.db.json";
    {
        std::ofstream Stream(Path);
        Stream << R"({"schema": "unknown/1", "records": []})";
    }
    AssetDatabase Database;
    Database.setPath(Path);
    auto const Result = Database.load();
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::DatabaseIoFailed);
}
