// AssetEnvelopeTests.cpp — PAS1 二进制封装的往返与拒收路径契约测试.

#include "TestHarness.hpp"

#include <infra/asset/Asset.hpp>
#include <infra/functions/url/Url.hpp>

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

} // namespace

TEST_CASE(AssetPackUnpackRoundtrip)
{
    infra::url::Url const Source = infra::url::Url::parse("content/test.bin");
    auto const Payload = makeBytes(256, 7);
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, Payload);

    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());
    CHECK_EQ(Packed->size(), 64u + Payload.size());   // 头 + 负载(无依赖)

    auto const Unpacked = Asset::unpack(*Packed, Source);
    REQUIRE(Unpacked.has_value());
    CHECK_EQ(Unpacked->type(), Original.type());
    CHECK_EQ(Unpacked->id(), Original.id());
    CHECK_EQ(Unpacked->payloadHash(), Original.payloadHash());
    CHECK_EQ(Unpacked->bytes().size(), Payload.size());
    CHECK(Unpacked->bytes()[0] == Payload[0]);
    CHECK(Unpacked->bytes()[255] == Payload[255]);
}

TEST_CASE(AssetPackCarriesDependencies)
{
    infra::url::Url const Source = infra::url::Url::parse("content/ui.uid");
    std::vector<infra::url::Url> Dependencies = {
        infra::url::Url::parse("content/fonts/main.ttf"),
        infra::url::Url::parse("content/textures/icon.png"),
    };
    Asset AssetValue = Asset::fromUrl(Source, EAssetType::UIDesc);
    REQUIRE(AssetValue.finishLoad(makeBytes(16), Dependencies).has_value());

    auto const Packed = AssetValue.pack();
    REQUIRE(Packed.has_value());
    auto const Unpacked = Asset::unpack(*Packed, Source);
    REQUIRE(Unpacked.has_value());
    CHECK_EQ(Unpacked->dependencies().size(), 2u);
    CHECK_EQ(Unpacked->dependencies()[0], Dependencies[0]);
    CHECK_EQ(Unpacked->dependencies()[1], Dependencies[1]);
}

TEST_CASE(AssetUnpackRejectsBadMagic)
{
    auto Blob = makeBytes(64, 0);
    auto const Result = Asset::unpack(Blob, infra::url::Url::parse("x.pas"));
    CHECK(!Result.has_value());
    CHECK(Result.error().find("magic") != std::string::npos);
}

TEST_CASE(AssetUnpackRejectsTruncated)
{
    infra::url::Url const Source = infra::url::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(128, 3));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    // 截断: 去掉负载最后 1 字节 → 长度/哈希任一校验必须拒绝
    std::vector<std::byte> Truncated(Packed->begin(), Packed->end() - 1);
    auto const Result = Asset::unpack(Truncated, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetUnpackRejectsCorruptedPayload)
{
    infra::url::Url const Source = infra::url::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(128, 3));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    std::vector<std::byte> Corrupted = *Packed;
    Corrupted.back() = static_cast<std::byte>(
        std::to_integer<uint8_t>(Corrupted.back()) ^ 0xFFu);
    auto const Result = Asset::unpack(Corrupted, Source);
    CHECK(!Result.has_value());
    CHECK(Result.error().find("hash") != std::string::npos);
}

TEST_CASE(AssetUnpackRejectsCorruptedHeader)
{
    infra::url::Url const Source = infra::url::Url::parse("content/test.bin");
    Asset const Original = Asset::fromBytes(Source, EAssetType::Unknown, makeBytes(64, 1));
    auto const Packed = Original.pack();
    REQUIRE(Packed.has_value());

    // 篡改头中不参与 HeaderCrc 之外的字段(依赖计数 @56)会先被 HeaderCrc 拦截
    std::vector<std::byte> Corrupted = *Packed;
    Corrupted[57] = static_cast<std::byte>(
        std::to_integer<uint8_t>(Corrupted[57]) ^ 0xFFu);
    auto const Result = Asset::unpack(Corrupted, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetUnpackRejectsTruncatedDependencyTable)
{
    infra::url::Url const Source = infra::url::Url::parse("content/ui.uid");
    Asset AssetValue = Asset::fromUrl(Source, EAssetType::UIDesc);
    REQUIRE(AssetValue.finishLoad(makeBytes(8),
                                  {infra::url::Url::parse("content/fonts/main.ttf")}).has_value());
    auto const Packed = AssetValue.pack();
    REQUIRE(Packed.has_value());

    // 头声明 1 条依赖, 但负载前字节被裁掉(依赖表截断)
    size_t const PayloadOffset = 64 + 2;   // 头 + u16 长度前缀
    std::vector<std::byte> Truncated(Packed->begin(), Packed->begin() + PayloadOffset);
    Truncated.push_back(static_cast<std::byte>(0xAB));   // 假负载, 长度不符
    auto const Result = Asset::unpack(Truncated, Source);
    CHECK(!Result.has_value());
}

TEST_CASE(AssetFinishLoadRejectsDoubleInjection)
{
    Asset AssetValue = Asset::fromUrl(infra::url::Url::parse("content/a.bin"), EAssetType::Unknown);
    REQUIRE(AssetValue.finishLoad(makeBytes(4)).has_value());
    auto const Second = AssetValue.finishLoad(makeBytes(4));
    CHECK(!Second.has_value());
}

TEST_CASE(AssetInferTypeFromUrl)
{
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("cube.obj")), EAssetType::Mesh);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("hero.fbx")), EAssetType::Mesh);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("icon.png")), EAssetType::Texture);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("albedo.dds")), EAssetType::TextureContainer);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("albedo.ktx2")), EAssetType::TextureContainer);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("panel.uid")), EAssetType::UIDesc);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("main.ttf")), EAssetType::Font);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("noext")), EAssetType::Unknown);
    CHECK_EQ(Asset::inferTypeFromUrl(infra::url::Url::parse("UPPER.PNG")), EAssetType::Texture);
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
