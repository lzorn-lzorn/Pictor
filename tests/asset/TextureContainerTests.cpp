// TextureContainerTests.cpp — 容器纹理(KTX1/KTX2/DDS)导入与转码的契约测试.
//
// 测试进程内直接用 libktx 写侧 API(链接 ktx 目标)生成 KTX2 文件,
// 覆盖: 透传/元数据/转码/非转码拒绝/损坏拒绝/DDS 各变体/KTX1 手工构造。

#include "TestHarness.hpp"

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/Url.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/texture/AssetBinding.hpp>
#include <infra/texture/ContainerTexture.hpp>

#include <ktx.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

inline constexpr uint32_t VkFormatRgba8Unorm = 37;   // VK_FORMAT_R8G8B8A8_UNORM

// ---- libktx 写侧助手(仅测试使用) ----

[[nodiscard]] std::vector<std::byte> makeRgba8Ktx2(uint32_t Width, uint32_t Height,
                                                   uint32_t FillRgba)
{
    ktxTextureCreateInfo Info{};
    Info.vkFormat = VkFormatRgba8Unorm;
    Info.baseWidth = Width;
    Info.baseHeight = Height;
    Info.baseDepth = 1;
    Info.numDimensions = 2;
    Info.numLevels = 1;
    Info.numLayers = 1;
    Info.numFaces = 1;
    Info.isArray = KTX_FALSE;
    Info.generateMipmaps = KTX_FALSE;

    std::vector<uint8_t> Pixels(static_cast<size_t>(Width) * Height * 4);
    for (size_t Index = 0; Index < Pixels.size(); Index += 4) {
        Pixels[Index + 0] = static_cast<uint8_t>(FillRgba & 0xFFu);
        Pixels[Index + 1] = static_cast<uint8_t>((FillRgba >> 8) & 0xFFu);
        Pixels[Index + 2] = static_cast<uint8_t>((FillRgba >> 16) & 0xFFu);
        Pixels[Index + 3] = static_cast<uint8_t>((FillRgba >> 24) & 0xFFu);
    }

    ktxTexture2* Texture = nullptr;
    REQUIRE(ktxTexture2_Create(&Info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &Texture)
            == KTX_SUCCESS);
    REQUIRE(Texture != nullptr);
    struct Guard {
        ktxTexture2* Texture;
        ~Guard() { if (Texture) { ktxTexture_Destroy(ktxTexture(Texture)); } }
    } GuardValue{Texture};

    REQUIRE(ktxTexture_SetImageFromMemory(ktxTexture(Texture), 0, 0, 0,
                                          Pixels.data(), Pixels.size())
            == KTX_SUCCESS);

    ktx_uint8_t* Data = nullptr;
    ktx_size_t Size = 0;
    REQUIRE(ktxTexture2_WriteToMemory(Texture, &Data, &Size) == KTX_SUCCESS);
    std::vector<std::byte> Out(Size);
    std::memcpy(Out.data(), Data, Size);
    free(Data);
    return Out;
}

/** @brief RGBA8 KTX2 → ETC1S basis 超压缩(4x4 均匀色, 单块, 可无损往返)。 */
[[nodiscard]] std::vector<std::byte> makeBasisKtx2(uint32_t Width, uint32_t Height,
                                                   uint32_t FillRgba)
{
    REQUIRE(Width >= 4 && Height >= 4 && Width % 4 == 0 && Height % 4 == 0);
    ktxTextureCreateInfo Info{};
    Info.vkFormat = VkFormatRgba8Unorm;
    Info.baseWidth = Width;
    Info.baseHeight = Height;
    Info.baseDepth = 1;
    Info.numDimensions = 2;
    Info.numLevels = 1;
    Info.numLayers = 1;
    Info.numFaces = 1;
    Info.isArray = KTX_FALSE;
    Info.generateMipmaps = KTX_FALSE;

    std::vector<uint8_t> Pixels(static_cast<size_t>(Width) * Height * 4);
    for (size_t Index = 0; Index < Pixels.size(); Index += 4) {
        Pixels[Index + 0] = static_cast<uint8_t>(FillRgba & 0xFFu);
        Pixels[Index + 1] = static_cast<uint8_t>((FillRgba >> 8) & 0xFFu);
        Pixels[Index + 2] = static_cast<uint8_t>((FillRgba >> 16) & 0xFFu);
        Pixels[Index + 3] = static_cast<uint8_t>((FillRgba >> 24) & 0xFFu);
    }

    ktxTexture2* Texture = nullptr;
    REQUIRE(ktxTexture2_Create(&Info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &Texture)
            == KTX_SUCCESS);
    REQUIRE(Texture != nullptr);
    struct Guard {
        ktxTexture2* Texture;
        ~Guard() { if (Texture) { ktxTexture_Destroy(ktxTexture(Texture)); } }
    } GuardValue{Texture};

    REQUIRE(ktxTexture_SetImageFromMemory(ktxTexture(Texture), 0, 0, 0,
                                          Pixels.data(), Pixels.size())
            == KTX_SUCCESS);

    ktxBasisParams Params{};
    Params.structSize = sizeof(Params);
    Params.codec = KTX_BASIS_CODEC_ETC1S;
    Params.etc1sCompressionLevel = KTX_ETC1S_DEFAULT_COMPRESSION_LEVEL;
    Params.threadCount = 1;
    REQUIRE(ktxTexture2_CompressBasisEx(Texture, &Params) == KTX_SUCCESS);

    ktx_uint8_t* Data = nullptr;
    ktx_size_t Size = 0;
    REQUIRE(ktxTexture2_WriteToMemory(Texture, &Data, &Size) == KTX_SUCCESS);
    std::vector<std::byte> Out(Size);
    std::memcpy(Out.data(), Data, Size);
    free(Data);
    return Out;
}

/** @brief 手工构造 KTX1(未压缩 RGBA8, 2x2): identifier + 64B 头 + 像素。 */
[[nodiscard]] std::vector<std::byte> makeKtx1Rgba8()
{
    auto PushU32 = [](std::vector<std::byte>& Out, uint32_t Value) {
        for (int Shift = 0; Shift < 32; Shift += 8) {
            Out.push_back(static_cast<std::byte>((Value >> Shift) & 0xFFu));
        }
    };
    std::vector<std::byte> Out;
    for (uint8_t const Byte : {0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x31u, 0x31u,
                               0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au}) {
        Out.push_back(static_cast<std::byte>(Byte));
    }
    PushU32(Out, 0x04030201u);   // 小端标记
    PushU32(Out, 0x1401u);       // glType = GL_UNSIGNED_BYTE
    PushU32(Out, 1u);            // glTypeSize
    PushU32(Out, 0x1908u);       // glFormat = GL_RGBA
    PushU32(Out, 0x8058u);       // glInternalFormat = GL_RGBA8
    PushU32(Out, 0x1908u);       // glBaseInternalFormat = GL_RGBA
    PushU32(Out, 2u);            // pixelWidth
    PushU32(Out, 2u);            // pixelHeight
    PushU32(Out, 0u);            // pixelDepth
    PushU32(Out, 0u);            // numberOfArrayElements
    PushU32(Out, 1u);            // numberOfFaces
    PushU32(Out, 1u);            // numberOfMipmapLevels
    PushU32(Out, 0u);            // bytesOfKeyValueData
    PushU32(Out, 16u);           // imageSize
    for (int Index = 0; Index < 16; ++Index) {
        Out.push_back(static_cast<std::byte>(Index * 16));   // 0x00 0x10 .. 0xF0
    }
    return Out;
}

/** @brief 手工构造 DDS(未压缩 RGBA8, 2x2, pitch=8)。 */
[[nodiscard]] std::vector<std::byte> makeDdsUncompressed()
{
    auto PushU32 = [](std::vector<std::byte>& Out, uint32_t Value) {
        for (int Shift = 0; Shift < 32; Shift += 8) {
            Out.push_back(static_cast<std::byte>((Value >> Shift) & 0xFFu));
        }
    };
    std::vector<std::byte> Out;
    PushU32(Out, 0x20534444u);            // 'DDS '
    PushU32(Out, 124u);                   // dwSize
    PushU32(Out, 0x1u | 0x2u | 0x4u | 0x8u | 0x1000u);   // CAPS|HEIGHT|WIDTH|PITCH|PIXELFORMAT
    PushU32(Out, 2u);                     // dwHeight
    PushU32(Out, 2u);                     // dwWidth
    PushU32(Out, 8u);                     // dwPitchOrLinearSize = 2*4
    PushU32(Out, 0u);                     // dwDepth
    PushU32(Out, 1u);                     // dwMipMapCount
    for (int Index = 0; Index < 11; ++Index) {
        PushU32(Out, 0u);                 // dwReserved1[11]
    }
    PushU32(Out, 32u);                    // ddspf.dwSize
    PushU32(Out, 0x40u | 0x1u);           // ddspf.dwFlags = RGB | ALPHAPIXELS
    PushU32(Out, 0u);                     // ddspf.dwFourCC
    PushU32(Out, 32u);                    // ddspf.dwRGBBitCount
    PushU32(Out, 0x000000FFu);            // R mask
    PushU32(Out, 0x0000FF00u);            // G mask
    PushU32(Out, 0x00FF0000u);            // B mask
    PushU32(Out, 0xFF000000u);            // A mask
    PushU32(Out, 0x1000u);                // dwCaps = TEXTURE
    PushU32(Out, 0u);                     // dwCaps2
    PushU32(Out, 0u);                     // dwCaps3
    PushU32(Out, 0u);                     // dwCaps4
    PushU32(Out, 0u);                     // dwReserved2
    for (int Index = 0; Index < 16; ++Index) {
        Out.push_back(static_cast<std::byte>(Index * 16));
    }
    return Out;
}

/** @brief 手工构造 DX10 DDS(BC1, 2x2 → 8 字节块)。 */
[[nodiscard]] std::vector<std::byte> makeDdsDx10Bc1()
{
    auto PushU32 = [](std::vector<std::byte>& Out, uint32_t Value) {
        for (int Shift = 0; Shift < 32; Shift += 8) {
            Out.push_back(static_cast<std::byte>((Value >> Shift) & 0xFFu));
        }
    };
    std::vector<std::byte> Out;
    PushU32(Out, 0x20534444u);
    PushU32(Out, 124u);
    PushU32(Out, 0x1u | 0x2u | 0x4u | 0x1000u);
    PushU32(Out, 2u);                     // dwHeight
    PushU32(Out, 2u);                     // dwWidth
    PushU32(Out, 8u);                     // dwPitchOrLinearSize(BC1 2x2 = 8)
    PushU32(Out, 0u);
    PushU32(Out, 1u);
    for (int Index = 0; Index < 11; ++Index) {
        PushU32(Out, 0u);
    }
    PushU32(Out, 32u);
    PushU32(Out, 0x4u);                   // ddspf.dwFlags = DDPF_FOURCC
    PushU32(Out, 0x30315844u);            // ddspf.dwFourCC = 'DX10'
    PushU32(Out, 0u);
    PushU32(Out, 0u); PushU32(Out, 0u); PushU32(Out, 0u); PushU32(Out, 0u);
    PushU32(Out, 0x1000u);                // dwCaps
    PushU32(Out, 0u);
    PushU32(Out, 0u);
    PushU32(Out, 0u);
    PushU32(Out, 0u);
    // DDS_HEADER_DXT10
    PushU32(Out, 71u);                    // dxgiFormat = BC1_UNORM
    PushU32(Out, 3u);                     // resourceDimension = TEXTURE2D
    PushU32(Out, 0u);                     // miscFlag
    PushU32(Out, 1u);                     // arraySize
    PushU32(Out, 0u);                     // miscFlags2
    for (int Index = 0; Index < 8; ++Index) {
        Out.push_back(static_cast<std::byte>(0));
    }
    return Out;
}

/** @brief 容器纹理集成装配(翻译器 + 服务; 无缓存/数据库)。 */
struct ContainerFixture {
    TranslatorRegistry Translators;
    std::unique_ptr<ImportService> Service;

    ContainerFixture()
    {
        infra::texture::registerAssetIntegration(Translators, AssetCodecRegistry::instance());
        Service = std::make_unique<ImportService>(ImportServiceConfig{
            &Translators, nullptr, nullptr, PipelineConfig::defaults(), {}});
    }

    [[nodiscard]] ImportRequest makeRequest(char const* Name,
                                            ETextureImportMode Mode) const
    {
        ImportRequest Request;
        Request.Source = Url::parse(Name);
        Request.Settings.TextureMode = Mode;
        return Request;
    }
};

} // namespace

TEST_CASE(Ktx2PassThroughImportsWithMetadata)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeRgba8Ktx2(4, 4, 0x0A141E28u);
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("albedo.ktx2", ETextureImportMode::PassThrough), Source);
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->AssetValue.type(), EAssetType::TextureContainer);

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK_EQ(Texture->Kind, infra::texture::EContainerKind::Ktx2);
    CHECK_EQ(Texture->Width, 4u);
    CHECK_EQ(Texture->Height, 4u);
    CHECK_EQ(Texture->MipLevels, 1u);
    CHECK_EQ(Texture->PixelFormat, 37u);
    CHECK(!Texture->Supercompressed);
    CHECK(Texture->FormatName == "VK_FORMAT_R8G8B8A8_UNORM");
    CHECK_EQ(Texture->Bytes.size(), Source.size());
}

TEST_CASE(Ktx2BasisPassThroughKeepsSupercompression)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeBasisKtx2(4, 4, 0x0A141E28u);
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("albedo.ktx2", ETextureImportMode::PassThrough), Source);
    REQUIRE(Result.has_value());

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK(Texture->Supercompressed);
    // 透传: 负载与源逐字节一致
    CHECK_EQ(Result->AssetValue.bytes().size(), Source.size());
    CHECK(std::equal(Result->AssetValue.bytes().begin(), Result->AssetValue.bytes().end(),
                     Source.begin()));
}

TEST_CASE(Ktx2BasisTranscodeToRgba8)
{
    ContainerFixture Fixture;
    // 4-bit 端点量化下精确可表示的均匀色(0x00/0x11/0x22/0x33 为 17 的倍数)
    std::vector<std::byte> const Source = makeBasisKtx2(4, 4, 0x33221100u);
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("albedo.ktx2", ETextureImportMode::TranscodeRgba8), Source);
    REQUIRE(Result.has_value());

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK(!Texture->Supercompressed);   // 转码后无超压缩
    CHECK_EQ(Texture->Width, 4u);
    CHECK(Texture->FormatName == "VK_FORMAT_R8G8B8A8_UNORM");
    // 字节已变化(发生了真实转码)
    CHECK(Result->AssetValue.bytes().size() != Source.size()
          || !std::equal(Result->AssetValue.bytes().begin(),
                         Result->AssetValue.bytes().end(), Source.begin()));

    // 转码产物可读回像素: 单块均匀色(ETC1S 有损 → 容差比较)
    auto Pixels = infra::texture::readKtxRgba8Pixels(Result->AssetValue.bytes(), 1u << 20);
    REQUIRE(Pixels.has_value());
    CHECK_EQ(Pixels->size(), 4u * 4 * 4);
    for (size_t Index = 0; Index < Pixels->size(); Index += 4) {
        auto Near = [](uint8_t Actual, uint8_t Expected) {
            int32_t const Delta = static_cast<int32_t>(Actual) - static_cast<int32_t>(Expected);
            return Delta >= -2 && Delta <= 2;
        };
        CHECK(Near((*Pixels)[Index + 0], 0x00u));
        CHECK(Near((*Pixels)[Index + 1], 0x11u));
        CHECK(Near((*Pixels)[Index + 2], 0x22u));
        CHECK(Near((*Pixels)[Index + 3], 0x33u));
    }
}

TEST_CASE(Ktx2PlainRgba8TranscodeModeIsIdentity)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeRgba8Ktx2(4, 4, 0x01020304u);
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("albedo.ktx2", ETextureImportMode::TranscodeRgba8), Source);
    REQUIRE(Result.has_value());
    // 已满足"非超压缩 RGBA8": 负载原样(无转码)
    CHECK_EQ(Result->AssetValue.bytes().size(), Source.size());
    CHECK(std::equal(Result->AssetValue.bytes().begin(), Result->AssetValue.bytes().end(),
                     Source.begin()));
}

TEST_CASE(Ktx1ImportsWithMetadata)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeKtx1Rgba8();
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("legacy.ktx", ETextureImportMode::PassThrough), Source);
    REQUIRE(Result.has_value());

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK_EQ(Texture->Kind, infra::texture::EContainerKind::Ktx1);
    CHECK_EQ(Texture->Width, 2u);
    CHECK_EQ(Texture->Height, 2u);
    CHECK_EQ(Texture->PixelFormat, 0x8058u);   // GL_RGBA8
}

TEST_CASE(Ktx1TranscodeRejected)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeKtx1Rgba8();
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("legacy.ktx", ETextureImportMode::TranscodeRgba8), Source);
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::Unsupported);
}

TEST_CASE(KtxCorruptionRejected)
{
    ContainerFixture Fixture;
    std::vector<std::byte> Garbage = {std::byte{0xAB}, std::byte{0x4B}};
    auto const BadMagic = Fixture.Service->importBytes(
        Fixture.makeRequest("bad.ktx2", ETextureImportMode::PassThrough), Garbage);
    CHECK(!BadMagic.has_value());
    CHECK_EQ(BadMagic.error().Code, EImportErrorCode::TranslateFailed);

    // 合法头被截断: 有效 KTX2 砍掉一半 → 解析失败
    std::vector<std::byte> const Source = makeRgba8Ktx2(4, 4, 1);
    std::vector<std::byte> Truncated(Source.begin(), Source.begin() + Source.size() / 2);
    auto const Cut = Fixture.Service->importBytes(
        Fixture.makeRequest("cut.ktx2", ETextureImportMode::PassThrough), Truncated);
    CHECK(!Cut.has_value());
}

TEST_CASE(DdsUncompressedImportsWithMetadata)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeDdsUncompressed();
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("legacy.dds", ETextureImportMode::PassThrough), Source);
    REQUIRE(Result.has_value());

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK_EQ(Texture->Kind, infra::texture::EContainerKind::Dds);
    CHECK_EQ(Texture->Width, 2u);
    CHECK_EQ(Texture->Height, 2u);
    CHECK_EQ(Texture->MipLevels, 1u);
    CHECK(Texture->FormatName == "uncompressed");
    CHECK(!Texture->Supercompressed);
    CHECK_EQ(Texture->Bytes.size(), Source.size());
}

TEST_CASE(DdsDx10Bc1ImportsWithFormatName)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeDdsDx10Bc1();
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("bc1.dds", ETextureImportMode::PassThrough), Source);
    REQUIRE(Result.has_value());

    infra::texture::ContainerTexture const* Texture =
        Result->AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK_EQ(Texture->PixelFormat, 71u);
    CHECK(Texture->FormatName == "dxgi:BC1_UNORM");
}

TEST_CASE(DdsTranscodeRejected)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const Source = makeDdsUncompressed();
    auto const Result = Fixture.Service->importBytes(
        Fixture.makeRequest("legacy.dds", ETextureImportMode::TranscodeRgba8), Source);
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::Unsupported);
}

TEST_CASE(DdsCorruptionRejected)
{
    ContainerFixture Fixture;
    std::vector<std::byte> const BadMagic(148, std::byte{0});
    auto const Magic = Fixture.Service->importBytes(
        Fixture.makeRequest("bad.dds", ETextureImportMode::PassThrough), BadMagic);
    CHECK(!Magic.has_value());

    std::vector<std::byte> const Source = makeDdsUncompressed();
    std::vector<std::byte> Truncated(Source.begin(), Source.begin() + 100);
    auto const Cut = Fixture.Service->importBytes(
        Fixture.makeRequest("cut.dds", ETextureImportMode::PassThrough), Truncated);
    CHECK(!Cut.has_value());
}

TEST_CASE(ContainerCodecRejectsGarbagePayload)
{
    std::vector<std::byte> const Garbage = {std::byte{1}, std::byte{2}};
    Asset AssetValue = Asset::fromBytes(
        Url::parse("x.ktx2"), EAssetType::TextureContainer, Garbage);
    CHECK(AssetValue.as<infra::texture::ContainerTexture>() == nullptr);
    CHECK(AssetValue.state() == EAssetState::Failed);
    CHECK(!AssetValue.error().empty());
}

TEST_CASE(ContainerSettingsModeAffectsCacheKey)
{
    // 同一源 + 不同导入模式 → 不同设置哈希 → 不同缓存键(产物隔离)
    ImportSettings PassThrough;
    ImportSettings Transcode;
    Transcode.TextureMode = ETextureImportMode::TranscodeRgba8;
    CHECK(PassThrough.contentHash() != Transcode.contentHash());
    CHECK_EQ(ImportSettings{}.Version, 2u);
    CHECK(textureImportModeName(ETextureImportMode::TranscodeRgba8) == "transcodeRgba8");
}
