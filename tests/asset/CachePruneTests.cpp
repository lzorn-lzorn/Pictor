// CachePruneTests.cpp — 缓存清理策略(存活集合 = 数据库记录)的契约测试.

#include "TestHarness.hpp"

#include <infra/asset/AssetCache.hpp>
#include <infra/asset/AssetDatabase.hpp>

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

[[nodiscard]] std::vector<std::byte> makeBlob(uint8_t Seed, size_t Size = 64)
{
    std::vector<std::byte> Bytes(Size);
    for (size_t Index = 0; Index < Size; ++Index) {
        Bytes[Index] = static_cast<std::byte>(static_cast<uint8_t>(Index + Seed));
    }
    return Bytes;
}

} // namespace

TEST_CASE(CachePruneRemovesUnreferencedEntries)
{
    std::string const Root = makeTempDir("cache_prune");
    AssetCache Cache;
    Cache.setDirectory(Root + "/cache");
    REQUIRE(Cache.store(0xAAAA, makeBlob(1), 1u << 20).has_value());
    REQUIRE(Cache.store(0xBBBB, makeBlob(2), 1u << 20).has_value());
    REQUIRE(Cache.store(0xCCCC, makeBlob(3), 1u << 20).has_value());

    // 数据库只记录 0xBBBB → 0xAAAA/0xCCCC 为孤儿
    AssetDatabase Database;
    Database.setPath("");
    AssetRecord Record;
    Record.Id = infra::GId::makeGuid();
    Record.Source = "content/a.ktx2";
    Record.CacheKeyValue = 0xBBBB;
    Database.put(std::move(Record));

    CachePruneStats const Stats = Cache.pruneUnreferenced(Database);
    CHECK_EQ(Stats.RemovedEntries, 2u);

    CHECK(!Cache.load(0xAAAA).has_value());   // 已清
    CHECK(Cache.load(0xBBBB).has_value());    // 存活
    CHECK(!Cache.load(0xCCCC).has_value());   // 已清
}

TEST_CASE(CachePruneRemovesOrphanTempFiles)
{
    std::string const Root = makeTempDir("cache_prune_tmp");
    AssetCache Cache;
    Cache.setDirectory(Root + "/cache");
    std::filesystem::create_directories(Root + "/cache");
    // 模拟原子写中断留下的临时文件
    {
        std::ofstream Stream(Root + "/cache/0123456789abcdef.pas.tmp", std::ios::binary);
        Stream << "partial";
    }
    {
        std::ofstream Stream(Root + "/cache/feedfacefeedface.pas.tmp", std::ios::binary);
        Stream << "partial";
    }

    AssetDatabase Database;
    Database.setPath("");
    CachePruneStats const Stats = Cache.pruneUnreferenced(Database);
    CHECK_EQ(Stats.RemovedTempFiles, 2u);
    CHECK(!std::filesystem::exists(Root + "/cache/0123456789abcdef.pas.tmp"));
    CHECK(!std::filesystem::exists(Root + "/cache/feedfacefeedface.pas.tmp"));
}

TEST_CASE(CachePruneToleratesMissingDirectory)
{
    AssetCache Cache;
    Cache.setDirectory("no_such_cache_dir_xyz");
    AssetDatabase Database;
    Database.setPath("");
    CachePruneStats const Stats = Cache.pruneUnreferenced(Database);
    CHECK_EQ(Stats.RemovedEntries, 0u);
    CHECK_EQ(Stats.RemovedTempFiles, 0u);
}
