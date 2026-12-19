// AssetTests.cpp — infra::asset 统一资产容器 / 字体封装 / 管理器测试.
//
// 覆盖(见 Asset.hpp 头注释): Url 构造与类型推断、字节注入与状态机、
// 失败重试、PAS1 pack/unpack 往返、腐坏输入拒绝(魔数/版本/标志/CRC/
// 哈希/截断)、解码器注册表与内置 Font codec、FontFile 格式识别
// (ttf/otf/ttc/woff/woff2/未知签名/截断/越界)、AssetManager 同步加载与
// Url/GId 双索引注册表.

#include "TestFramework.h"

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/FontFile.hpp>
#include <infra/asset/Url.hpp>
#include <infra/math/Hash.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace infra::asset;

// ---- 字节工具 ----

std::vector<std::byte> toBytes(std::span<uint8_t const> Bytes)
{
    std::vector<std::byte> Out;
    Out.reserve(Bytes.size());
    for (uint8_t B : Bytes) {
        Out.push_back(static_cast<std::byte>(B));
    }
    return Out;
}

// ---- 字体字节构造(布局见 FontFile.cpp 头注释) ----

struct ByteWriter {
    std::vector<uint8_t> B;

    void be16(uint16_t V)
    {
        B.push_back(static_cast<uint8_t>(V >> 8));
        B.push_back(static_cast<uint8_t>(V & 0xFF));
    }
    void be32(uint32_t V)
    {
        B.push_back(static_cast<uint8_t>(V >> 24));
        B.push_back(static_cast<uint8_t>(V >> 16));
        B.push_back(static_cast<uint8_t>(V >> 8));
        B.push_back(static_cast<uint8_t>(V));
    }
    void tag(char A, char B2, char C, char D)
    {
        B.push_back(static_cast<uint8_t>(A));
        B.push_back(static_cast<uint8_t>(B2));
        B.push_back(static_cast<uint8_t>(C));
        B.push_back(static_cast<uint8_t>(D));
    }
};

/** @brief 结构完整的 1 表 sfnt(44B): magic + numTables=1 + cmap 目录 + 16B 表体. */
std::vector<uint8_t> makeSfnt(uint32_t Magic)
{
    ByteWriter W;
    W.be32(Magic);
    W.be16(1);      // numTables
    W.be16(0);      // searchRange
    W.be16(0);      // entrySelector
    W.be16(0);      // rangeShift
    W.tag('c', 'm', 'a', 'p');
    W.be32(0);      // checksum
    W.be32(28);     // offset
    W.be32(16);     // length
    for (int I = 0; I < 16; ++I) {
        W.B.push_back(static_cast<uint8_t>(I));
    }
    return W.B;
}

std::vector<uint8_t> makeTtf() { return makeSfnt(0x00010000u); }
std::vector<uint8_t> makeOtf() { return makeSfnt(0x4F54544Fu); }   // 'OTTO'

std::vector<uint8_t> makeTtc()
{
    ByteWriter W;
    W.tag('t', 't', 'c', 'f');
    W.be32(0x00010000u);   // version
    W.be32(2);             // numFonts
    W.be32(20);            // offset[0]
    W.be32(20);            // offset[1]
    return W.B;
}

std::vector<uint8_t> makeWoff()
{
    ByteWriter W;
    W.tag('w', 'O', 'F', 'F');
    W.be32(0);             // flavor
    W.be32(68);            // length = 44 + 20 + 4
    W.be16(1);             // numTables
    W.be16(0);             // reserved
    W.be32(16);            // totalSfntSize
    W.be16(1);             // majorVersion
    W.be16(0);             // minorVersion
    W.be32(0);             // metaOffset
    W.be32(0);             // metaLength
    W.be32(0);             // metaOrigLength
    W.be32(0);             // privOffset
    W.be32(0);             // privLength
    W.tag('c', 'm', 'a', 'p');
    W.be32(64);            // offset
    W.be32(4);             // compLength
    W.be32(4);             // origLength
    W.be32(0);             // origChecksum
    for (int I = 0; I < 4; ++I) {
        W.B.push_back(static_cast<uint8_t>(I));
    }
    return W.B;
}

std::vector<uint8_t> makeWoff2()
{
    ByteWriter W;
    W.tag('w', 'O', 'F', '2');
    W.be32(0x00010000u);   // flavor
    W.be32(52);            // length = 48 + 4
    W.be16(1);             // numTables
    W.be16(0);             // reserved
    W.be32(16);            // totalSfntSize
    W.be32(4);             // totalCompressedSize
    W.be16(1);             // majorVersion
    W.be16(0);             // minorVersion
    W.be32(0);             // metaOffset
    W.be32(0);             // metaLength
    W.be32(0);             // metaOrigLength
    W.be32(0);             // privOffset
    W.be32(0);             // privLength
    for (int I = 0; I < 4; ++I) {
        W.B.push_back(static_cast<uint8_t>(I));
    }
    return W.B;
}

/** @brief 注册表测试用空解码器(编码/解码恒失败)。 */
class NullCodec final : public IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(Asset const&) override
    {
        return std::unexpected("null codec");
    }
    std::expected<std::vector<std::byte>, std::string> encode(infra::Any const&) override
    {
        return std::unexpected("null codec");
    }
};

} // namespace

// ---- 1. Url 构造与类型推断 ----
PICTOR_TEST_CASE(AssetConstruct_FromUrlInfersType)
{
    PICTOR_CHECK(Asset::fromUrl(Url::parse("x/001.jpeg")).type() == EAssetType::Image);
    PICTOR_CHECK(Asset::fromUrl(Url::parse("b.ttf")).type() == EAssetType::Font);
    PICTOR_CHECK(Asset::fromUrl(Url::parse("c.WOFF2")).type() == EAssetType::Font);   // 大小写不敏感
    PICTOR_CHECK(Asset::fromUrl(Url::parse("d.scene")).type() == EAssetType::Scene);
    PICTOR_CHECK(Asset::fromUrl(Url::parse("e.xyz")).type() == EAssetType::Unknown);
    PICTOR_CHECK(Asset::fromUrl(Url::parse("noext")).type() == EAssetType::Unknown);
    PICTOR_CHECK(Asset::fromUrl(Url::parse("light.light")).type() == EAssetType::Light);

    // 显式类别覆盖推断
    PICTOR_CHECK(Asset::fromUrl(Url::parse("a.txt"), EAssetType::Font).type() == EAssetType::Font);

    // 待加载壳: Empty 态、无字节、Url 已记录
    Asset Shell = Asset::fromUrl(Url::parse("a.png"));
    PICTOR_CHECK(Shell.state() == EAssetState::Empty);
    PICTOR_CHECK(Shell.bytes().empty());
    PICTOR_CHECK(Shell.url().path() == "a.png");
}

// ---- 2. 字节注入: Loaded 态、哈希、Id 补发 ----
PICTOR_TEST_CASE(AssetFromBytes_StateHashAndId)
{
    std::vector<uint8_t> const Raw{1, 2, 3, 4, 5};
    Asset A = Asset::fromBytes(Url::parse("data.bin"), EAssetType::Unknown, toBytes(Raw));

    PICTOR_CHECK(A.state() == EAssetState::Loaded);
    PICTOR_CHECK_EQ(A.size(), Raw.size());
    PICTOR_CHECK_EQ(A.payloadHash(), infra::hash::fnv1a64(Raw.data(), Raw.size()));
    PICTOR_CHECK(A.id().isValid());   // 全零身份已补发
    PICTOR_CHECK(A.error().empty());

    // 字节逐位一致
    std::vector<std::byte> const Expected = toBytes(Raw);
    PICTOR_CHECK(std::equal(A.bytes().begin(), A.bytes().end(), Expected.begin()));
}

// ---- 3. 状态守卫: 重复注入拒绝; 失败后可重试 ----
PICTOR_TEST_CASE(AssetFinishLoad_GuardsAndRetry)
{
    std::vector<uint8_t> const Raw{9, 9};
    Asset A = Asset::fromUrl(Url::parse("a.bin"));
    auto First = A.finishLoad(toBytes(Raw));
    PICTOR_CHECK(First.has_value());

    auto Second = A.finishLoad(toBytes(Raw));
    PICTOR_CHECK(!Second.has_value());   // Loaded 态重复注入被拒

    A.fail("boom");
    PICTOR_CHECK(A.state() == EAssetState::Failed);
    PICTOR_CHECK_EQ(A.error(), "boom");
    PICTOR_CHECK(!static_cast<bool>(A));   // operator bool: Failed → false

    auto Retry = A.finishLoad(toBytes(Raw));   // Failed → 可重试
    PICTOR_CHECK(Retry.has_value());
    PICTOR_CHECK(A.state() == EAssetState::Loaded);
    PICTOR_CHECK(A.error().empty());
}

// ---- 4. pack/unpack 往返: 元数据/负载/身份/依赖一致 ----
PICTOR_TEST_CASE(AssetPackUnpack_Roundtrip)
{
    std::vector<uint8_t> const Raw{0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11};
    Asset Source = Asset::fromUrl(Url::parse("content/main.scene"), EAssetType::Scene);
    auto Deps = Source.finishLoad(
        toBytes(Raw),
        {Url::parse("tex/wood.png"), Url::parse("mesh/hero.mesh")});
    PICTOR_CHECK(Deps.has_value());

    auto Packed = Source.pack();
    PICTOR_CHECK(Packed.has_value());
    PICTOR_CHECK_GE(Packed->size(), 64u + Raw.size() + 2 * 2);   // 头 + 负载 + 2 条依赖

    Asset Restored = *Asset::unpack(*Packed, Url::parse("content/main.scene"));
    PICTOR_CHECK(Restored.state() == EAssetState::Loaded);
    PICTOR_CHECK(Restored.type() == EAssetType::Scene);
    PICTOR_CHECK(Restored.url().path() == "content/main.scene");
    PICTOR_CHECK(Restored.id() == Source.id());                  // 身份随封装
    PICTOR_CHECK_EQ(Restored.payloadHash(), Source.payloadHash());
    PICTOR_CHECK_EQ(Restored.size(), Source.size());
    PICTOR_CHECK(std::equal(Restored.bytes().begin(), Restored.bytes().end(),
                            Source.bytes().begin()));

    // 依赖 Canonical 文本逐一一致
    PICTOR_CHECK_EQ(Restored.dependencies().size(), 2u);
    for (size_t I = 0; I < Source.dependencies().size(); ++I) {
        PICTOR_CHECK(Restored.dependencies()[I] == Source.dependencies()[I]);
    }

    // Origin 缺省: 来源 Url 无效(封装内不含)
    Asset NoOrigin = *Asset::unpack(*Packed);
    PICTOR_CHECK(!NoOrigin.url().isValid());

    // Empty 壳不可打包
    auto EmptyPack = Asset::fromUrl(Url::parse("a.png")).pack();
    PICTOR_CHECK(!EmptyPack.has_value());
}

// ---- 5. 腐坏输入逐项拒绝 ----
PICTOR_TEST_CASE(AssetUnpack_RejectsCorruption)
{
    std::vector<uint8_t> const Raw{1, 2, 3, 4};
    std::vector<std::byte> const Good =
        *Asset::fromBytes(Url::parse("a.bin"), EAssetType::Unknown, toBytes(Raw)).pack();

    PICTOR_CHECK(!Asset::unpack(std::span<std::byte const>(Good.data(), 10)).has_value());   // 过短
    PICTOR_CHECK(Asset::unpack({}).has_value() == false);

    {   // 魔数
        std::vector<std::byte> Bad = Good;
        Bad[0] = static_cast<std::byte>(0);
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("magic") != std::string::npos);
    }
    {   // 版本
        std::vector<std::byte> Bad = Good;
        Bad[5] = static_cast<std::byte>(9);
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("version") != std::string::npos);
    }
    {   // 保留标志位
        std::vector<std::byte> Bad = Good;
        Bad[7] = static_cast<std::byte>(0x80);
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("flags") != std::string::npos);
    }
    {   // 头 CRC(篡改 type 字段不回填 CRC)
        std::vector<std::byte> Bad = Good;
        Bad[8] = static_cast<std::byte>(0x7F);
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("crc") != std::string::npos);
    }
    {   // 负载哈希(翻末字节)
        std::vector<std::byte> Bad = Good;
        Bad.back() ^= std::byte{0xFF};
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("hash") != std::string::npos);
    }
    {   // 截断(负载尺寸不符)
        std::vector<std::byte> Bad(Good.begin(), Good.end() - 1);
        auto R = Asset::unpack(Bad);
        PICTOR_CHECK(!R.has_value());
        PICTOR_CHECK(R.error().find("size") != std::string::npos);
    }
}

// ---- 6. 解码器注册表 ----
PICTOR_TEST_CASE(AssetCodecRegistry_RegisterAndFind)
{
    AssetCodecRegistry& Registry = AssetCodecRegistry::instance();

    PICTOR_CHECK(Registry.find(EAssetType::Font) != nullptr);      // 内置 Font codec
    PICTOR_CHECK(Registry.find(EAssetType::Scene) == nullptr);     // 模块未注册

    PICTOR_CHECK(Registry.registerCodec(EAssetType::Camera, std::make_unique<NullCodec>()));
    PICTOR_CHECK(Registry.find(EAssetType::Camera) != nullptr);
    PICTOR_CHECK(!Registry.registerCodec(EAssetType::Camera, std::make_unique<NullCodec>()));   // 重复拒绝
}

// ---- 7. 无解码器类别的 as<T>() 落 Failed 并留诊断 ----
PICTOR_TEST_CASE(AssetAs_NoCodecFails)
{
    std::vector<uint8_t> const Raw{1};
    Asset A = Asset::fromBytes(Url::parse("a.bin"), EAssetType::Scene, toBytes(Raw));

    PICTOR_CHECK(A.as<int>() == nullptr);
    PICTOR_CHECK(A.state() == EAssetState::Failed);
    PICTOR_CHECK(A.error().find("no codec") != std::string::npos);
    PICTOR_CHECK(A.error().find("scene") != std::string::npos);   // 诊断含类别名
}

// ---- 8. Font codec 端到端: 字节 → Asset → FontFile ----
PICTOR_TEST_CASE(AssetFont_DecodeTtf)
{
    std::vector<uint8_t> const Ttf = makeTtf();
    Asset FontAsset = Asset::fromBytes(Url::parse("fonts/main.ttf"), EAssetType::Font, toBytes(Ttf));

    FontFile const* Font = FontAsset.as<FontFile>();
    PICTOR_CHECK(Font != nullptr);
    if (Font) {
        PICTOR_CHECK(Font->Format == EFontFormat::Ttf);
        PICTOR_CHECK_EQ(Font->NumTables, 1u);
        PICTOR_CHECK_EQ(Font->Bytes.size(), Ttf.size());
        PICTOR_CHECK(std::equal(Font->Bytes.begin(), Font->Bytes.end(), Ttf.begin()));
    }
    PICTOR_CHECK(FontAsset.state() == EAssetState::Ready);

    // 缓存命中 + 类型不匹配返回 nullptr(状态不变, 无错误)
    PICTOR_CHECK(FontAsset.as<FontFile>() == Font);
    PICTOR_CHECK(FontAsset.as<std::string>() == nullptr);
    PICTOR_CHECK(FontAsset.state() == EAssetState::Ready);
    PICTOR_CHECK(FontAsset.error().empty());
}

// ---- 9. 非法字体负载: 解码失败落 Failed ----
PICTOR_TEST_CASE(AssetFont_BadPayloadFails)
{
    std::vector<uint8_t> const Bad{0x00, 0x01, 0x02, 0x03, 0x04};
    Asset FontAsset = Asset::fromBytes(Url::parse("bad.ttf"), EAssetType::Font, toBytes(Bad));

    PICTOR_CHECK(FontAsset.as<FontFile>() == nullptr);
    PICTOR_CHECK(FontAsset.state() == EAssetState::Failed);
    PICTOR_CHECK(FontAsset.error().find("font") != std::string::npos);
}

// ---- 10. FontFile 格式识别与结构校验 ----
PICTOR_TEST_CASE(FontFile_FormatDetection)
{
    auto const Ttf = loadFontFromMemory(makeTtf());
    PICTOR_CHECK(Ttf.has_value());
    PICTOR_CHECK(Ttf->Format == EFontFormat::Ttf);
    PICTOR_CHECK_EQ(Ttf->NumTables, 1u);

    auto const Otf = loadFontFromMemory(makeOtf());
    PICTOR_CHECK(Otf.has_value());
    PICTOR_CHECK(Otf->Format == EFontFormat::Otf);

    auto const Ttc = loadFontFromMemory(makeTtc());
    PICTOR_CHECK(Ttc.has_value());
    PICTOR_CHECK(Ttc->Format == EFontFormat::Ttc);
    PICTOR_CHECK_EQ(Ttc->NumTables, 2u);   // 集合内字体数

    auto const Woff = loadFontFromMemory(makeWoff());
    PICTOR_CHECK(Woff.has_value());
    PICTOR_CHECK(Woff->Format == EFontFormat::Woff);
    PICTOR_CHECK_EQ(Woff->NumTables, 1u);

    auto const Woff2 = loadFontFromMemory(makeWoff2());
    PICTOR_CHECK(Woff2.has_value());
    PICTOR_CHECK(Woff2->Format == EFontFormat::Woff2);
}

PICTOR_TEST_CASE(FontFile_RejectsMalformed)
{
    {   // 未知签名
        std::vector<uint8_t> const Unknown{0xAB, 0xCD, 0xEF, 0x01, 0, 0, 0, 0, 0, 0, 0, 0};
        PICTOR_CHECK(!loadFontFromMemory(Unknown).has_value());
    }
    {   // 头部截断
        std::vector<uint8_t> const Short{0, 1, 0, 0};
        PICTOR_CHECK(!loadFontFromMemory(Short).has_value());
    }
    {   // sfnt 目录截断(头部声称 1 表但缺目录)
        std::vector<uint8_t> const Ttf = makeTtf();
        std::vector<uint8_t> const Cut(Ttf.begin(), Ttf.begin() + 12);
        PICTOR_CHECK(!loadFontFromMemory(Cut).has_value());
    }
    {   // 表越界(offset 100 超过文件)
        ByteWriter W;
        W.be32(0x00010000u);
        W.be16(1);
        W.be16(0);
        W.be16(0);
        W.be16(0);
        W.tag('c', 'm', 'a', 'p');
        W.be32(0);
        W.be32(100);
        W.be32(16);
        for (int I = 0; I < 16; ++I) {
            W.B.push_back(0);
        }
        PICTOR_CHECK(!loadFontFromMemory(W.B).has_value());
    }
}

// ---- 11. AssetManager: 文件加载端到端 + 双索引注册表 ----
PICTOR_TEST_CASE(AssetManager_LoadSyncFileEndToEnd)
{
    namespace Fs = std::filesystem;
    Fs::path const Dir = Fs::temp_directory_path() / "pictor_asset_tests";
    Fs::create_directories(Dir);
    Fs::path const TtfPath = Dir / "bundled.ttf";
    Fs::path const TxtPath = Dir / "note.txt";
    {
        std::vector<uint8_t> const Ttf = makeTtf();
        std::ofstream(Dir / "bundled.ttf", std::ios::binary)
            .write(reinterpret_cast<char const*>(Ttf.data()),
                   static_cast<std::streamsize>(Ttf.size()));
        std::ofstream(Dir / "note.txt", std::ios::binary) << "hello asset";
    }

    AssetManager Manager;
    Manager.registerProvider(std::make_unique<FileProvider>());

    // ① 字体文件: 推断 Font → 解码为 FontFile(全链路)
    auto Loaded = Manager.loadSync(Url::fromFile(TtfPath.string()));
    PICTOR_CHECK(Loaded.has_value());
    if (Loaded) {
        PICTOR_CHECK(Loaded->type() == EAssetType::Font);
        PICTOR_CHECK(Loaded->state() == EAssetState::Loaded);
        FontFile const* Font = Loaded->as<FontFile>();
        PICTOR_CHECK(Font != nullptr);
        PICTOR_CHECK(Font != nullptr && Font->Format == EFontFormat::Ttf);
    }
    PICTOR_CHECK_EQ(Manager.size(), 1u);

    // ② 注册表命中: 同 Url 缓存, 同身份; findByUrl/findById 可达
    if (Loaded) {
        auto Again = Manager.loadSync(Url::fromFile(TtfPath.string()));
        PICTOR_CHECK(Again.has_value());
        PICTOR_CHECK(Again->id() == Loaded->id());
        PICTOR_CHECK_EQ(Manager.size(), 1u);

        PICTOR_CHECK(Manager.findByUrl(Loaded->url()) != nullptr);
        PICTOR_CHECK(Manager.findById(Loaded->id()) != nullptr);
        PICTOR_CHECK(Manager.findByUrl(Url::parse("nope.bin")) == nullptr);
    }

    // ③ 未知扩展名: 纯字节容器
    auto Text = Manager.loadSync(Url::fromFile(TxtPath.string()));
    PICTOR_CHECK(Text.has_value());
    if (Text) {
        PICTOR_CHECK(Text->type() == EAssetType::Unknown);
        PICTOR_CHECK_EQ(Text->size(), 11u);   // "hello asset"
    }
    PICTOR_CHECK_EQ(Manager.size(), 2u);

    // ④ 文件不存在 → 失败; 无 Provider 的 scheme → 失败
    auto Missing = Manager.loadSync(Url::fromFile((Dir / "ghost.ttf").string()));
    PICTOR_CHECK(!Missing.has_value());

    auto Http = Manager.loadSync(Url::parse("http://h/x.ttf"));
    PICTOR_CHECK(!Http.has_value());
    PICTOR_CHECK(Http.error().find("no asset provider") != std::string::npos);

    Fs::remove_all(Dir);
}
