// ============================================================================
// AssetManagerTests.cpp — 运行时资产 API 契约测试(创建/查询/变更/删除/持久化)
// ============================================================================

#include "TestHarness.hpp"

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/mesh/MeshData.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

[[nodiscard]] std::vector<std::byte> makeBytes(size_t Count, uint8_t Seed = 0)
{
    std::vector<std::byte> Bytes(Count);
    for (size_t Index = 0; Index < Count; ++Index) {
        Bytes[Index] = static_cast<std::byte>(static_cast<uint8_t>(Index + Seed));
    }
    return Bytes;
}

[[nodiscard]] MeshData makeTriangle()
{
    MeshData Mesh;
    Mesh.Vertices = {{0, 0, 0, 0, 0, 1, 0, 0}, {1, 0, 0, 0, 0, 1, 1, 0},
                     {0, 1, 0, 0, 0, 1, 0, 1}};
    Mesh.Indices = {0, 1, 2};
    Mesh.computeBounds();
    return Mesh;
}

/** @brief 带文件 Provider 的管理器夹具。 */
struct ManagerFixture {
    AssetManager Manager;

    ManagerFixture()
    {
        Manager.registerProvider(std::make_unique<FileProvider>());
        // 触发内置 codec(Font/Mesh/Scene)注册(首次 instance() 访问)
        (void)AssetCodecRegistry::instance();
    }
};

} // namespace

TEST_CASE(ManagerLoadSyncAndQuery)
{
    // 落一个临时文件, 走 FileProvider 同步加载
    std::filesystem::path const Path = "asset_tests_tmp/runtime_load.bin";
    std::filesystem::create_directories(Path.parent_path());
    {
        std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
        auto const Bytes = makeBytes(64, 5);
        Stream.write(reinterpret_cast<char const*>(Bytes.data()),
                     static_cast<std::streamsize>(Bytes.size()));
    }
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::fromFile(Path.string());
    auto const Loaded = Fixture.Manager.loadSync(Url);
    REQUIRE(Loaded.has_value());
    // 同 Url 二次加载返回同一句柄
    auto const Again = Fixture.Manager.loadSync(Url);
    REQUIRE(Again.has_value());
    CHECK(*Again == *Loaded);
    CHECK(Fixture.Manager.isAlive(*Loaded));
    auto const ByUrl = Fixture.Manager.find(Url);
    REQUIRE(ByUrl.has_value());
    CHECK(*ByUrl == *Loaded);
    auto const ById = Fixture.Manager.find(Fixture.Manager.asset(*Loaded)->id());
    REQUIRE(ById.has_value());
    CHECK(*ById == *Loaded);
    std::optional<Asset> const Value = Fixture.Manager.asset(*Loaded);
    REQUIRE(Value.has_value());
    CHECK_EQ(Value->size(), 64u);
}

TEST_CASE(ManagerCreateFromNative)
{
    ManagerFixture Fixture;
    MeshData const Mesh = makeTriangle();
    infra::Url const Url = infra::Url::parse("runtime/triangle.mesh");
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(Created.has_value());
    // 冲突: 同 Url 再创建 → AlreadyExists
    auto const Clash = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(!Clash.has_value());
    CHECK(Clash.error().Code == EAssetErrorCode::AlreadyExists);
    // 解码往返
    std::optional<Asset> const Value = Fixture.Manager.asset(*Created);
    REQUIRE(Value.has_value());
    MeshData const* Decoded = Value->as<MeshData>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Indices.size(), 3u);
    CHECK_EQ(Decoded->Vertices.size(), 3u);
}

TEST_CASE(ManagerCreateFromBytesAndDuplicate)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/raw.asset");
    auto const Created = Fixture.Manager.createFromBytes(Url, EAssetType::Unknown, makeBytes(12, 3));
    REQUIRE(Created.has_value());
    auto const Copy = Fixture.Manager.duplicate(*Created, infra::Url::parse("runtime/raw2.asset"));
    REQUIRE(Copy.has_value());
    std::optional<Asset> const Source = Fixture.Manager.asset(*Created);
    std::optional<Asset> const Duplicate = Fixture.Manager.asset(*Copy);
    REQUIRE(Source.has_value());
    REQUIRE(Duplicate.has_value());
    CHECK(Source->contentId() == Duplicate->contentId());   // 内容同源
    CHECK(Source->id() != Duplicate->id());                 // 身份独立
    CHECK(Source->url() != Duplicate->url());
}

TEST_CASE(ManagerMutateReencodesPayload)
{
    ManagerFixture Fixture;
    MeshData Mesh = makeTriangle();
    infra::Url const Url = infra::Url::parse("runtime/mutate.mesh");
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(Created.has_value());
    ContentId const Before = Fixture.Manager.asset(*Created)->contentId();
    // 修改原生对象 → 重编码 → 内容身份变化
    auto const Mutated = Fixture.Manager.mutate<MeshData>(*Created, [](MeshData& Target) {
        Target.Vertices[0].PositionX = 42.0f;
        Target.computeBounds();
    });
    REQUIRE(Mutated.has_value());
    ContentId const After = Fixture.Manager.asset(*Created)->contentId();
    CHECK(Before != After);
    MeshData const* Decoded = Fixture.Manager.asset(*Created)->as<MeshData>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Vertices[0].PositionX, 42.0f);
    // 死句柄 mutate → NotFound
    AssetHandle const Dead{12345, 1};
    auto const OnDead = Fixture.Manager.mutate<MeshData>(Dead, [](MeshData&) {});
    REQUIRE(!OnDead.has_value());
    CHECK(OnDead.error().Code == EAssetErrorCode::NotFound);
}

TEST_CASE(ManagerRenameReindexes)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/old.mesh");
    MeshData const Mesh = makeTriangle();
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(Created.has_value());
    infra::Url const NewUrl = infra::Url::parse("runtime/new.mesh");
    REQUIRE(Fixture.Manager.rename(*Created, NewUrl).has_value());
    CHECK(!Fixture.Manager.find(Url).has_value());
    CHECK(Fixture.Manager.find(NewUrl).has_value());
    CHECK(Fixture.Manager.asset(*Created)->url() == NewUrl);
}

TEST_CASE(ManagerCreateOrReplaceInvalidatesOld)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/replaced.mesh");
    MeshData const Mesh = makeTriangle();
    auto const First = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(First.has_value());
    MeshData Bigger = Mesh;
    Bigger.Vertices.emplace_back();
    auto const Second = Fixture.Manager.createOrReplace(Url, Asset::fromNative(Url, EAssetType::Mesh, Bigger).value());
    REQUIRE(Second.has_value());
    CHECK(*First != *Second);                       // 新句柄
    CHECK(!Fixture.Manager.isAlive(*First));        // 旧句柄失效
    CHECK_EQ(Fixture.Manager.asset(*Second)->as<MeshData>()->Vertices.size(), 4u);
}

TEST_CASE(ManagerUnloadAndReload)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/unload.mesh");
    MeshData const Mesh = makeTriangle();
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, Mesh);
    REQUIRE(Created.has_value());
    // 解码 → Ready, 卸解码 → Loaded, 再次解码可用
    REQUIRE(Fixture.Manager.asset(*Created)->as<MeshData>() != nullptr);
    REQUIRE(Fixture.Manager.unloadDecoded(*Created).has_value());
    CHECK_EQ(Fixture.Manager.asset(*Created)->state(), EAssetState::Loaded);
    REQUIRE(Fixture.Manager.asset(*Created)->as<MeshData>() != nullptr);
    // 卸负载 → Empty, 句柄与身份仍在
    REQUIRE(Fixture.Manager.unloadPayload(*Created).has_value());
    CHECK_EQ(Fixture.Manager.asset(*Created)->state(), EAssetState::Empty);
    CHECK(Fixture.Manager.isAlive(*Created));
}

TEST_CASE(ManagerEvictAndDestroyPolicies)
{
    ManagerFixture Fixture;
    MeshData const Mesh = makeTriangle();
    infra::Url const Base = infra::Url::parse("runtime/base.mesh");
    infra::Url const User = infra::Url::parse("runtime/user.mesh");
    auto const BaseHandle = Fixture.Manager.create(Base, EAssetType::Mesh, Mesh);
    auto const UserHandle = Fixture.Manager.create(User, EAssetType::Mesh, Mesh);
    REQUIRE(BaseHandle.has_value());
    REQUIRE(UserHandle.has_value());
    // 依赖边: user 引用 base
    REQUIRE(Fixture.Manager.asset(*UserHandle)->addDependency(Base).has_value());
    CHECK_EQ(Fixture.Manager.findDependents(Base).size(), 1u);

    // FailIfReferenced: 有依赖方 → 拒绝
    auto const Refused = Fixture.Manager.destroy(Base);
    REQUIRE(!Refused.has_value());
    CHECK(Refused.error().Code == EAssetErrorCode::StillReferenced);
    CHECK(Fixture.Manager.isAlive(*BaseHandle));

    // Force: 无视依赖, 仅删目标
    REQUIRE(Fixture.Manager.destroy(Base, EDeletePolicy::Force).has_value());
    CHECK(!Fixture.Manager.isAlive(*BaseHandle));
    CHECK(Fixture.Manager.isAlive(*UserHandle));

    // Cascade: 依赖方一并失效出册
    infra::Url const SecondBase = infra::Url::parse("runtime/base2.mesh");
    auto const SecondBaseHandle = Fixture.Manager.create(SecondBase, EAssetType::Mesh, Mesh);
    REQUIRE(SecondBaseHandle.has_value());
    REQUIRE(Fixture.Manager.asset(*UserHandle)->addDependency(SecondBase).has_value());
    REQUIRE(Fixture.Manager.destroy(SecondBase, EDeletePolicy::Cascade).has_value());
    CHECK(!Fixture.Manager.isAlive(*SecondBaseHandle));
    CHECK(!Fixture.Manager.isAlive(*UserHandle));
}

TEST_CASE(ManagerEvictInvalidatesHandle)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/evict.mesh");
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, makeTriangle());
    REQUIRE(Created.has_value());
    REQUIRE(Fixture.Manager.evict(*Created).has_value());
    CHECK(!Fixture.Manager.isAlive(*Created));
    CHECK(!Fixture.Manager.asset(*Created).has_value());
    CHECK(!Fixture.Manager.find(Url).has_value());
    // 重复注销 → NotFound
    auto const Again = Fixture.Manager.evict(*Created);
    REQUIRE(!Again.has_value());
    CHECK(Again.error().Code == EAssetErrorCode::NotFound);
}

TEST_CASE(ManagerSaveAndLoadUserRoundtrip)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/saved.mesh");
    auto const Created = Fixture.Manager.create(Url, EAssetType::Mesh, makeTriangle());
    REQUIRE(Created.has_value());
    std::string const Path = "asset_tests_tmp/runtime_saved.asset";
    std::filesystem::create_directories("asset_tests_tmp");
    REQUIRE(Fixture.Manager.save(*Created, Path).has_value());

    // 另起管理器(模拟另一会话)读回
    ManagerFixture Second;
    auto const Loaded = Second.Manager.loadUser(Path);
    REQUIRE(Loaded.has_value());
    std::optional<Asset> const Value = Second.Manager.asset(*Loaded);
    REQUIRE(Value.has_value());
    CHECK_EQ(Value->type(), EAssetType::Mesh);
    CHECK(Value->contentId() == Fixture.Manager.asset(*Created)->contentId());
    MeshData const* Decoded = Value->as<MeshData>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Indices.size(), 3u);
    std::filesystem::remove(Path);
}

TEST_CASE(ManagerRegisterOrGetStableIdentity)
{
    ManagerFixture Fixture;
    infra::Url const Url = infra::Url::parse("runtime/stable.mesh");
    Asset First = Asset::fromNative(Url, EAssetType::Mesh, makeTriangle()).value();
    AssetHandle const FirstHandle = Fixture.Manager.registerOrGet(std::move(First));
    Asset Second = Asset::fromNative(Url, EAssetType::Mesh, makeTriangle()).value();
    AssetHandle const SecondHandle = Fixture.Manager.registerOrGet(std::move(Second));
    CHECK(FirstHandle == SecondHandle);   // 先到先得, 同 Url 同句柄
    CHECK_EQ(Fixture.Manager.count(), 1u);
}
