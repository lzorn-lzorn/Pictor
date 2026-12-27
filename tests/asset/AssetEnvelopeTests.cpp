// AssetEnvelopeTests.cpp — PAS2 二进制封装的往返与拒收路径契约测试.

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/common/Url.hpp>

#include <cstdint>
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

// PAS2 布局: 头 96B + 节表 1×32B + 负载(无依赖时)
inline constexpr size_t PasHeaderSize = 96;
inline constexpr size_t PasSectionTableSize = 32;

} // namespace

TEST_CASE(AssetPackUnpackRoundtrip)
{
    infra::Url const Source = infra::Url::parse("content/test.bin");
    auto const Payload = makeBytes(256, 7);
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, Payload);

    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());
    CHECK_EQ(Packed->size(), PasHeaderSize + PasSectionTableSize + Payload.size());

    auto const Unpacked = Asset::unpack(*Packed, Source);
    REQUIRE(Unpacked.has_value());
    CHECK_EQ(Unpacked->type(), Original.type());
    CHECK_EQ(Unpacked->id(), Original.id());
    CHECK(Unpacked->contentId() == Original.contentId());
    CHECK(Unpacked->contentId().isValid());
    CHECK_EQ(Unpacked->bytes().size(), Payload.size());
    CHECK(Unpacked->bytes()[0] == Payload[0]);
    CHECK(Unpacked->bytes()[255] == Payload[255]);
}

TEST_CASE(AssetPackCarriesTypedDependencies)
{
    infra::Url const Source = infra::Url::parse("content/ui.uid");
    std::vector<AssetDependency> Dependencies = {
        {EAssetDependencyRole::TextureBinding, infra::Url::parse("content/fonts/main.ttf"), 0x11},
        {EAssetDependencyRole::TextureBinding, infra::Url::parse("content/textures/icon.png"), 0x22},
    };
    Asset AssetValue = Asset::fromUrl(Source, EAssetType::UIDesc);
    REQUIRE(AssetValue.finishLoad(makeBytes(16), Dependencies).has_value());

    auto const Packed = AssetValue.pack();
    REQUIRE(Packed.has_value());
    auto const Unpacked = Asset::unpack(*Packed, Source);
    REQUIRE(Unpacked.has_value());
    CHECK_EQ(Unpacked->dependencies().size(), 2u);
    CHECK(Unpacked->dependencies()[0].UrlValue == Dependencies[0].UrlValue);
    CHECK_EQ(Unpacked->dependencies()[0].Role, EAssetDependencyRole::TextureBinding);
    CHECK_EQ(Unpacked->dependencies()[0].ContentHash, 0x11u);
    CHECK(Unpacked->dependencies()[1].UrlValue == Dependencies[1].UrlValue);
    CHECK_EQ(Unpacked->dependencies()[1].ContentHash, 0x22u);
}

TEST_CASE(AssetDependencyAddRemove)
{
    infra::Url const Source = infra::Url::parse("content/test.bin");
    infra::Url const Dep = infra::Url::parse("content/other.bin");
    Asset AssetValue = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(8));
    REQUIRE(AssetValue.addDependency(Dep, EAssetDependencyRole::ForeignRef, 7).has_value());
    // 幂等: 同 (Url, Role) 不重复
    REQUIRE(AssetValue.addDependency(Dep, EAssetDependencyRole::ForeignRef, 7).has_value());
    CHECK_EQ(AssetValue.dependencies().size(), 1u);
    // 不同角色可并存
    REQUIRE(AssetValue.addDependency(Dep, EAssetDependencyRole::Generic, 0).has_value());
    CHECK_EQ(AssetValue.dependencies().size(), 2u);
    // 删除该 Url 的全部角色边
    REQUIRE(AssetValue.removeDependency(Dep).has_value());
    CHECK_EQ(AssetValue.dependencies().size(), 0u);
    auto const Missing = AssetValue.removeDependency(Dep);
    CHECK(!Missing.has_value());
}

TEST_CASE(AssetUnpackRejectsBadMagic)
{
    auto Blob = makeBytes(96, 0);
    auto const Result = Asset::unpack(Blob, infra::Url::parse("x.asset"));
    CHECK(!Result.has_value());
    CHECK(Result.error().find("magic") != std::string::npos);
}

TEST_CASE(AssetUnpackRejectsTruncated)
{
    infra::Url const Source = infra::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(128, 3));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    // 截断: 去掉负载最后 1 字节 → 长度/内容身份任一校验必须拒绝
    std::vector<std::byte> Truncated(Packed->begin(), Packed->end() - 1);
    auto const Result = Asset::unpack(Truncated, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetUnpackRejectsCorruptedPayload)
{
    infra::Url const Source = infra::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(128, 3));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    std::vector<std::byte> Corrupted = *Packed;
    Corrupted.back() = static_cast<std::byte>(
        std::to_integer<uint8_t>(Corrupted.back()) ^ 0xFFu);
    auto const Result = Asset::unpack(Corrupted, Source);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("content id") != std::string::npos);
}

TEST_CASE(AssetUnpackRejectsCorruptedHeader)
{
    infra::Url const Source = infra::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(64, 1));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    // 篡改头字段(依赖计数 @80)会先被 HeaderCrc 拦截
    std::vector<std::byte> Corrupted = *Packed;
    Corrupted[81] = static_cast<std::byte>(
        std::to_integer<uint8_t>(Corrupted[81]) ^ 0xFFu);
    auto const Result = Asset::unpack(Corrupted, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetUnpackRejectsTruncatedDependencyTable)
{
    infra::Url const Source = infra::Url::parse("content/ui.uid");
    Asset AssetValue = Asset::fromUrl(Source, EAssetType::UIDesc);
    REQUIRE(AssetValue.finishLoad(
                makeBytes(8),
                {{EAssetDependencyRole::Generic,
                  infra::Url::parse("content/fonts/main.ttf"), 0}})
                .has_value());
    auto const Packed = AssetValue.pack();
    REQUIRE(Packed.has_value());

    // 头声明 1 条依赖, 但依赖表被裁掉(节表偏移界外)
    std::vector<std::byte> Truncated(Packed->begin(), Packed->begin() + PasHeaderSize);
    auto const Result = Asset::unpack(Truncated, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetFinishLoadRejectsDoubleInjection)
{
    Asset AssetValue = Asset::fromUrl(infra::Url::parse("content/a.bin"), EAssetType::Unknown);
    REQUIRE(AssetValue.finishLoad(makeBytes(4)).has_value());
    auto const Second = AssetValue.finishLoad(makeBytes(4));
    CHECK(!Second.has_value());
}

TEST_CASE(AssetCloneDeepCopiesWithNewIdentity)
{
    infra::Url const Source = infra::Url::parse("content/a.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(16, 9));
    Asset const Copy = Original.clone(infra::Url::parse("content/b.bin"));
    CHECK_EQ(Copy.type(), Original.type());
    CHECK(Copy.id() != Original.id());
    CHECK(Copy.url() != Original.url());
    CHECK(Copy.contentId() == Original.contentId());
    CHECK(Copy.bytes().size() == Original.bytes().size());
}

TEST_CASE(AssetUnloadSemantics)
{
    infra::Url const Source = infra::Url::parse("content/a.bin");
    Asset AssetValue = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(16, 9));
    infra::GId const Id = AssetValue.id();
    AssetValue.unloadPayload();
    CHECK_EQ(AssetValue.state(), EAssetState::Empty);
    CHECK_EQ(AssetValue.id(), Id);               // 身份保留
    CHECK_EQ(AssetValue.url(), Source);          // 定位符保留
    CHECK_EQ(AssetValue.size(), 0u);
    // 重新注入后内容身份恢复
    REQUIRE(AssetValue.finishLoad(makeBytes(16, 9)).has_value());
    CHECK(AssetValue.contentId().isValid());
}

TEST_CASE(AssetInferTypeFromUrl)
{
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("cube.obj")), EAssetType::Mesh);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("hero.fbx")), EAssetType::Mesh);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("icon.png")), EAssetType::Texture);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("albedo.dds")), EAssetType::TextureContainer);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("albedo.ktx2")), EAssetType::TextureContainer);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("panel.uid")), EAssetType::UIDesc);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("main.ttf")), EAssetType::Font);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("items.csv")), EAssetType::DataTable);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("items.xlsx")), EAssetType::DataTable);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("noext")), EAssetType::Unknown);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::Url::parse("UPPER.PNG")), EAssetType::Texture);
}

TEST_CASE(GIdToStringParseRoundtrip)
{
    // 回归: GId::toString 的输出必须能被 GId::parse 原样读回(数据库持久化依赖)
    infra::GId const Id = infra::GId::makeGuid();
    std::string const Text = Id.toString();
    infra::GId Parsed;
    REQUIRE(infra::GId::parse(Text, Parsed));
    CHECK_EQ(Parsed.A, Id.A);
    CHECK_EQ(Parsed.B, Id.B);
    CHECK_EQ(Parsed.C, Id.C);
    CHECK_EQ(Parsed.D, Id.D);
    // 带大括号形态同样可读
    infra::GId Braced;
    REQUIRE(infra::GId::parse(Id.toString(true), Braced));
    CHECK_EQ(Braced, Id);
}
