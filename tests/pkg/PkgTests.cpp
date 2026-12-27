// ============================================================================
// PkgTests.cpp — infra/asset/pkg 运行时包模块契约测试
// ============================================================================
//
// 覆盖: 3 资产打包往返(PAS2 逐字节一致 + unpack 内容身份 + fastKey 查找 +
// 确定性重建)/ 100 条索引二分查找(逆序入列, 排序正确性由查找正确性隐式
// 验证)/ 构建器错误路径(空输入 / 同哈希不同内容 / 条目上限 / 非法信封)/
// 腐坏输入拒绝(截断 / 魔数翻转 / 条目偏移越界 / 排序破坏, 无崩溃)/
// PakProvider 端到端(AssetManager::loadSync → 负载字节相等 + as<MeshData>
// 解码往返 + 权威性裁决 + 未命中 NotFound)。

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/asset/pkg/PakProvider.hpp>
#include <infra/asset/pkg/PkgBuilder.hpp>
#include <infra/asset/pkg/PkgReader.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace infra::pkg;
using namespace infra::asset;

namespace {

[[nodiscard]] std::vector<std::byte> makePayload(size_t Count, uint8_t Seed = 0)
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

/** @brief span<byte const> 与 vector<byte> 逐字节相等。 */
[[nodiscard]] bool bytesEqual(std::span<std::byte const> Left,
                              std::vector<std::byte> const& Right)
{
    return Left.size() == Right.size()
        && std::equal(Left.begin(), Left.end(), Right.begin(), Right.end());
}

/** @brief 测试临时文件守卫: 析构时删除文件与(已空的)目录。 */
struct TempPathGuard {
    std::filesystem::path Path;
    ~TempPathGuard()
    {
        std::error_code Ec;
        std::filesystem::remove(Path, Ec);
        std::filesystem::remove(Path.parent_path(), Ec);
    }
};

} // namespace

TEST_CASE(BuildThreeAssetsRoundTrip)
{
    // 3 个不同负载的资产 → pack → buildBundle → openMemory → 逐 Url 取回
    std::vector<std::pair<infra::Url, std::vector<std::byte>>> SourceEntries;
    std::vector<std::vector<std::byte>> Payloads;
    std::vector<Asset> Originals;
    for (int Index = 0; Index < 3; ++Index) {
        infra::Url const Url = infra::Url::parse("pkgtest/asset_" + std::to_string(Index) + ".bin");
        std::vector<std::byte> const Payload =
            makePayload(16 + static_cast<size_t>(Index) * 16, static_cast<uint8_t>(Index));
        Asset const Original = Asset::fromBytes(Url, EAssetType::Unknown, Payload);
        auto Packed = Original.pack();
        REQUIRE(Packed.has_value());
        Payloads.push_back(Payload);
        Originals.push_back(Original);
        SourceEntries.emplace_back(Url, std::move(*Packed));
    }
    auto Bundle = buildBundle(PkgBuildInput{SourceEntries});
    REQUIRE(Bundle.has_value());
    std::vector<std::byte> const OriginalBundleBytes = *Bundle;   // openMemory 会移走 *Bundle
    auto Reader = PkgReader::openMemory(std::move(*Bundle));
    REQUIRE(Reader.has_value());
    CHECK_EQ(Reader->entryCount(), 3u);

    for (int Index = 0; Index < 3; ++Index) {
        // 按 Url 查找: 与打包信封逐字节一致
        auto Found = Reader->findEntry(Originals[Index].url());
        REQUIRE(Found.has_value());
        CHECK(*Found == SourceEntries[Index].second);
        // 信封解包: 负载一致 + 内容身份一致
        auto Unpacked = Asset::unpack(*Found, Originals[Index].url());
        REQUIRE(Unpacked.has_value());
        CHECK(bytesEqual(Unpacked->bytes(), Payloads[Index]));
        CHECK(Unpacked->contentId() == Originals[Index].contentId());
        // 内容快键查找: 同一信封
        auto ByFastKey = Reader->findEntryByFastKey(Originals[Index].contentId().fastKey());
        REQUIRE(ByFastKey.has_value());
        CHECK(*ByFastKey == SourceEntries[Index].second);
    }

    // 确定性: 同输入重建逐字节一致
    auto BundleAgain = buildBundle(PkgBuildInput{SourceEntries});
    REQUIRE(BundleAgain.has_value());
    CHECK(*BundleAgain == OriginalBundleBytes);

    // 未命中
    auto Missing = Reader->findEntry(infra::Url::parse("pkgtest/missing.bin"));
    REQUIRE(!Missing.has_value());
}

TEST_CASE(HundredEntryBundleBinarySearch)
{
    // 逆序入列(强制构建器排序); 全部 100 条逐一命中 = 排序 + 二分正确性的隐式验证
    std::vector<std::pair<infra::Url, std::vector<std::byte>>> Entries;
    std::vector<std::vector<std::byte>> PackedList;
    std::vector<infra::Url> Urls;
    for (int Index = 99; Index >= 0; --Index) {
        std::string const Name = "pkgtest/many/asset_"
            + std::string(Index < 10 ? "0" : "") + std::to_string(Index) + ".bin";
        infra::Url const Url = infra::Url::parse(Name);
        std::vector<std::byte> const Payload =
            makePayload(64 + static_cast<size_t>(Index % 5), static_cast<uint8_t>(Index));
        Asset const Original = Asset::fromBytes(Url, EAssetType::Unknown, Payload);
        auto Packed = Original.pack();
        REQUIRE(Packed.has_value());
        Urls.push_back(Url);
        PackedList.push_back(std::move(*Packed));
        Entries.emplace_back(Url, PackedList.back());
    }
    auto Bundle = buildBundle(PkgBuildInput{Entries});
    REQUIRE(Bundle.has_value());
    auto Reader = PkgReader::openMemory(std::move(*Bundle));
    REQUIRE(Reader.has_value());
    CHECK_EQ(Reader->entryCount(), 100u);
    for (size_t Index = 0; Index < 100; ++Index) {
        auto Found = Reader->findEntry(Urls[Index]);
        REQUIRE(Found.has_value());
        CHECK(*Found == PackedList[Index]);
    }
    REQUIRE(!Reader->findEntry(infra::Url::parse("pkgtest/many/asset_100.bin")).has_value());
}

TEST_CASE(BuilderErrorPaths)
{
    // 空输入
    REQUIRE(!buildBundle(PkgBuildInput{}).has_value());

    infra::Url const Url = infra::Url::parse("pkgtest/dup.bin");
    // 构建器要求条目为合法 PAS2 信封: 经 Asset::pack 生成真实信封
    std::vector<std::byte> const PayloadA = makePayload(12, 1);
    std::vector<std::byte> const PayloadB = makePayload(16, 2);
    auto const PackedA = Asset::fromBytes(Url, EAssetType::Unknown, PayloadA).pack();
    auto const PackedB = Asset::fromBytes(Url, EAssetType::Unknown, PayloadB).pack();
    REQUIRE(PackedA.has_value());
    REQUIRE(PackedB.has_value());

    // 同 Url(同哈希)不同内容 → 拒绝
    PkgBuildInput Clash;
    Clash.Entries.push_back({Url, *PackedA});
    Clash.Entries.push_back({Url, *PackedB});
    REQUIRE(!buildBundle(Clash).has_value());

    // 同 Url 同内容 → 允许(设计: 仅内容不同才拒绝)
    PkgBuildInput SameContent;
    SameContent.Entries.push_back({Url, *PackedA});
    SameContent.Entries.push_back({Url, *PackedA});
    auto SameBundle = buildBundle(SameContent);
    REQUIRE(SameBundle.has_value());
    auto SameReader = PkgReader::openMemory(std::move(*SameBundle));
    REQUIRE(SameReader.has_value());
    CHECK_EQ(SameReader->entryCount(), 2u);

    // 条目数上限(EntryCountMax 覆盖缺省 16M)
    PkgBuildInput OverCap;
    for (int Index = 0; Index < 5; ++Index) {
        infra::Url const U = infra::Url::parse("pkgtest/cap_" + std::to_string(Index) + ".bin");
        OverCap.Entries.push_back({U, makePayload(8, static_cast<uint8_t>(Index))});
    }
    REQUIRE(!buildBundle(OverCap, 4).has_value());

    // 非法信封(非 PAS2 字节) → 拒绝
    PkgBuildInput BadEnvelope;
    BadEnvelope.Entries.push_back({infra::Url::parse("pkgtest/bad.bin"), makePayload(64, 9)});
    REQUIRE(!buildBundle(BadEnvelope).has_value());
}

TEST_CASE(CorruptionRejected)
{
    // 合法包(3 条)
    std::vector<std::pair<infra::Url, std::vector<std::byte>>> Entries;
    for (int Index = 0; Index < 3; ++Index) {
        infra::Url const Url = infra::Url::parse("pkgtest/corrupt_" + std::to_string(Index) + ".bin");
        Asset const Original = Asset::fromBytes(
            Url, EAssetType::Unknown, makePayload(24, static_cast<uint8_t>(Index)));
        auto Packed = Original.pack();
        REQUIRE(Packed.has_value());
        Entries.emplace_back(Url, std::move(*Packed));
    }
    auto Good = buildBundle(PkgBuildInput{Entries});
    REQUIRE(Good.has_value());
    size_t const HeaderPos = Good->size() - PkgHeaderSize;

    // ① 截断(整体对半 / 只剩 8 字节)
    std::vector<std::byte> Truncated(Good->begin(), Good->begin() + Good->size() / 2);
    REQUIRE(!PkgReader::openMemory(std::move(Truncated)).has_value());
    std::vector<std::byte> Tiny(Good->begin(), Good->begin() + 8);
    REQUIRE(!PkgReader::openMemory(std::move(Tiny)).has_value());

    // ② 魔数翻转(文件头在末尾 20B)
    std::vector<std::byte> BadMagic(*Good);
    BadMagic[BadMagic.size() - PkgHeaderSize] ^= std::byte{0xFF};
    REQUIRE(!PkgReader::openMemory(std::move(BadMagic)).has_value());

    // ③ 条目偏移越界: 索引第一条 Offset 改到入口区之外
    std::vector<std::byte> BadOffset(*Good);
    {
        std::span<std::byte const> const View(BadOffset);
        uint64_t const IndexOffset = impl::readU64Le(View, HeaderPos + 12);
        impl::writeU32Le(BadOffset.data() + static_cast<size_t>(IndexOffset) + 16, 0xFFFF'FFF0u);
    }
    REQUIRE(!PkgReader::openMemory(std::move(BadOffset)).has_value());

    // ④ 排序破坏: 第 2 条哈希置最大、第 3 条置 0 → 违反升序
    std::vector<std::byte> BadSort(*Good);
    {
        std::span<std::byte const> const View(BadSort);
        uint64_t const IndexOffset = impl::readU64Le(View, HeaderPos + 12);
        impl::writeU64Le(BadSort.data() + static_cast<size_t>(IndexOffset) + PkgEntrySize,
                         0xFFFF'FFFF'FFFF'FFFFull);
        impl::writeU64Le(BadSort.data() + static_cast<size_t>(IndexOffset) + PkgEntrySize * 2, 0ull);
    }
    REQUIRE(!PkgReader::openMemory(std::move(BadSort)).has_value());

    // ⑤ 合法打开后的未命中查询(无崩溃, 带上下文错误)
    auto Reader = PkgReader::openMemory(std::move(*Good));
    REQUIRE(Reader.has_value());
    REQUIRE(!Reader->findEntry(infra::Url::parse("pkgtest/absent.bin")).has_value());
    REQUIRE(!Reader->findEntryByFastKey(0xDEAD'BEEF'CAFE'F00Dull).has_value());
}

TEST_CASE(PakProviderEndToEnd)
{
    // 构造: 一个 Mesh 资产 + 一个 Unknown 字节资产
    infra::Url const MeshUrl = infra::Url::parse("pkg/e2e/triangle.mesh");
    infra::Url const DataUrl = infra::Url::parse("pkg/e2e/data.bin");
    MeshData const Mesh = makeTriangle();
    auto Serialized = Mesh.serialize();
    REQUIRE(Serialized.has_value());
    std::vector<std::byte> const DataPayload = makePayload(32, 7);

    Asset const MeshAsset = Asset::fromBytes(MeshUrl, EAssetType::Mesh, *Serialized);
    Asset const DataAsset = Asset::fromBytes(DataUrl, EAssetType::Unknown, DataPayload);
    auto PackedMesh = MeshAsset.pack();
    auto PackedData = DataAsset.pack();
    REQUIRE(PackedMesh.has_value());
    REQUIRE(PackedData.has_value());

    PkgBuildInput Input;
    Input.Entries.emplace_back(MeshUrl, std::move(*PackedMesh));
    Input.Entries.emplace_back(DataUrl, std::move(*PackedData));
    auto Bundle = buildBundle(Input);
    REQUIRE(Bundle.has_value());

    // 落盘(测试临时目录, 析构清理)
    std::filesystem::path const Path = "pkg_tests_tmp/e2e_bundle.pkg";
    TempPathGuard Guard{Path};
    std::filesystem::create_directories(Path.parent_path());
    {
        std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
        REQUIRE(Stream.is_open());
        Stream.write(reinterpret_cast<char const*>(Bundle->data()),
                     static_cast<std::streamsize>(Bundle->size()));
    }

    auto Provider = openPakProvider(Path.string());
    REQUIRE(Provider.has_value());

    // 权威性裁决
    CHECK((*Provider)->isAuthorityFor(MeshUrl));
    CHECK((*Provider)->isAuthorityFor(DataUrl));
    CHECK(!(*Provider)->isAuthorityFor(infra::Url::parse("other/thing.mesh")));

    AssetManager Manager;
    Manager.registerProvider(std::move(*Provider));
    (void)AssetCodecRegistry::instance();   // 触发内置 codec(Mesh)

    // ① 字节资产: 负载相等性(不解码)
    auto DataHandle = Manager.loadSync(DataUrl);
    REQUIRE(DataHandle.has_value());
    std::optional<Asset> const DataValue = Manager.asset(*DataHandle);
    REQUIRE(DataValue.has_value());
    CHECK_EQ(DataValue->size(), DataPayload.size());
    CHECK(bytesEqual(DataValue->bytes(), DataPayload));
    CHECK(DataValue->contentId() == DataAsset.contentId());

    // ② Mesh 资产: 解码往返(as<MeshData>)
    auto MeshHandle = Manager.loadSync(MeshUrl);
    REQUIRE(MeshHandle.has_value());
    std::optional<Asset> const MeshValue = Manager.asset(*MeshHandle);
    REQUIRE(MeshValue.has_value());
    CHECK(MeshValue->type() == EAssetType::Mesh);
    CHECK(bytesEqual(MeshValue->bytes(), *Serialized));
    CHECK(MeshValue->contentId() == MeshAsset.contentId());
    MeshData const* Decoded = MeshValue->as<MeshData>();
    REQUIRE(Decoded != nullptr);
    CHECK_EQ(Decoded->Vertices.size(), 3u);
    CHECK_EQ(Decoded->Indices.size(), 3u);
    CHECK(Decoded->Vertices[0].PositionX == 0.0f && Decoded->Vertices[0].PositionY == 0.0f
          && Decoded->Vertices[0].PositionZ == 0.0f);

    // ③ 包内不含的 Url: 无权威 Provider → NotFound
    auto Miss = Manager.loadSync(infra::Url::parse("other/thing.mesh"));
    REQUIRE(!Miss.has_value());
    CHECK(Miss.error().Code == EAssetErrorCode::NotFound);
}
