// BasisTests.cpp — BasisCompressor(GPU 压缩步骤)契约测试(自包含断言骨架).
//
// 覆盖: RGBA8 → UASTC/ETC1S KTX2 编码 / 容器元数据 / 解码误差容差 /
// 尺寸契约(4 倍数 / 1x1 / 3x3) / sRGB 选项 / 确定性 / 资产系统往返。
//
// UASTC 注记(与 v1 infra::texture 的边界):
//   libktx 产出的 UASTC KTX2 按 KTX2 规范以 supercompressionScheme=NONE +
//   DFD model UASTC 存储(vkFormat=VK_FORMAT_UNDEFINED); infra::texture 的
//   Supercompressed(scheme != NONE)与 readKtxRgba8Pixels(按 scheme 识别 basis)
//   只覆盖 ETC1S/BasisLZ 路径 → UASTC 用例经 libktx 直接解码验证像素,
//   ETC1S 用例仍走 readKtxRgba8Pixels(任务指定的验证通道)。

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/cooktexture/BasisCompressor.hpp>
#include <infra/asset/texture/AssetBinding.hpp>
#include <infra/asset/texture/ContainerTexture.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <ktx.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "TestHarness.hpp"

using infra::cooktexture::BasisEncodeOptions;
using infra::cooktexture::EBasisMode;
using infra::cooktexture::ImageBuffer;
using infra::cooktexture::encodeBasis;

namespace {

inline constexpr uint32_t VkFormatRgba8Unorm = 37;  // VK_FORMAT_R8G8B8A8_UNORM
inline constexpr uint32_t VkFormatRgba8Srgb = 43;   // VK_FORMAT_R8G8B8A8_SRGB

// ---- 测试图像 ----

/** @brief 平滑 RGB 渐变(alpha 恒 255), 各通道沿轴线性变化。 */
[[nodiscard]] ImageBuffer makeGradient(uint32_t Width, uint32_t Height)
{
    ImageBuffer Image;
    Image.Width = Width;
    Image.Height = Height;
    Image.Pixels.resize(static_cast<size_t>(Width) * Height * 4);
    uint32_t const ScaleX = std::max(1u, Width - 1);
    uint32_t const ScaleY = std::max(1u, Height - 1);
    uint32_t const ScaleSum = std::max(1u, Width + Height - 2);
    for (uint32_t Y = 0; Y < Height; ++Y) {
        for (uint32_t X = 0; X < Width; ++X) {
            size_t const Index = (static_cast<size_t>(Y) * Width + X) * 4;
            Image.Pixels[Index + 0] = static_cast<uint8_t>((X * 255u) / ScaleX);
            Image.Pixels[Index + 1] = static_cast<uint8_t>((Y * 255u) / ScaleY);
            Image.Pixels[Index + 2] = static_cast<uint8_t>(((X + Y) * 255u) / ScaleSum);
            Image.Pixels[Index + 3] = 255;
        }
    }
    return Image;
}

/** @brief 恒定颜色图像。 */
[[nodiscard]] ImageBuffer makeConstant(uint32_t Width, uint32_t Height,
                                       uint8_t R, uint8_t G, uint8_t B, uint8_t A)
{
    ImageBuffer Image;
    Image.Width = Width;
    Image.Height = Height;
    Image.Pixels.resize(static_cast<size_t>(Width) * Height * 4);
    for (size_t Index = 0; Index < Image.Pixels.size(); Index += 4) {
        Image.Pixels[Index + 0] = R;
        Image.Pixels[Index + 1] = G;
        Image.Pixels[Index + 2] = B;
        Image.Pixels[Index + 3] = A;
    }
    return Image;
}

// ---- 解码(经 libktx; 见文件头 UASTC 注记) ----

/** @brief KTX2 字节 → level 0 RGBA8 像素(basis 数据先转码)。 */
[[nodiscard]] std::expected<std::vector<uint8_t>, std::string>
decodeKtx2ToRgba8(std::span<std::byte const> Bytes, size_t MaxPixels)
{
    ktxTexture2* Texture = nullptr;
    ktx_error_code_e Error = ktxTexture2_CreateFromMemory(
        reinterpret_cast<ktx_uint8_t const*>(Bytes.data()), Bytes.size(),
        KTX_TEXTURE_CREATE_LOAD_IMAGE_DATA_BIT, &Texture);
    if (Error != KTX_SUCCESS || !Texture) {
        return std::unexpected("decode: 载入失败");
    }
    struct Guard {
        ktxTexture2* Texture;
        ~Guard() { if (Texture) { ktxTexture_Destroy(ktxTexture(Texture)); } }
    } GuardValue{Texture};

    uint64_t const Pixels = static_cast<uint64_t>(Texture->baseWidth)
                          * Texture->baseHeight;
    if (Pixels > MaxPixels) {
        return std::unexpected("decode: 像素数超过上限");
    }
    if (ktxTexture2_NeedsTranscoding(Texture)) {
        Error = ktxTexture2_TranscodeBasis(Texture, KTX_TTF_RGBA32, 0);
        if (Error != KTX_SUCCESS) {
            return std::unexpected("decode: 转码失败");
        }
    } else if (Texture->vkFormat != VkFormatRgba8Unorm
               && Texture->vkFormat != VkFormatRgba8Srgb) {
        return std::unexpected("decode: 非 RGBA8 且无转码需求");
    }
    ktx_size_t const LayerBytes = 4ull * Texture->baseWidth * Texture->baseHeight;
    ktx_size_t Offset = 0;
    Error = ktxTexture_GetImageOffset(ktxTexture(Texture), 0, 0, 0, &Offset);
    if (Error != KTX_SUCCESS) {
        return std::unexpected("decode: 取图偏移失败");
    }
    std::vector<uint8_t> Out(static_cast<size_t>(LayerBytes));
    std::copy(ktxTexture_GetData(ktxTexture(Texture)) + Offset,
              ktxTexture_GetData(ktxTexture(Texture)) + Offset + LayerBytes,
              Out.begin());
    return Out;
}

/** @brief 逐通道最大绝对误差。 */
[[nodiscard]] int32_t maxChannelError(std::vector<uint8_t> const& Left,
                                      std::vector<uint8_t> const& Right)
{
    int32_t MaxError = 0;
    for (size_t Index = 0; Index < Left.size(); ++Index) {
        int32_t const Delta = static_cast<int32_t>(Left[Index])
                            - static_cast<int32_t>(Right[Index]);
        MaxError = std::max(MaxError, Delta < 0 ? -Delta : Delta);
    }
    return MaxError;
}

} // namespace

TEST_CASE(UastcGradientRoundtrip)
{
    ImageBuffer const Source = makeGradient(64, 64);
    BasisEncodeOptions Options;   // Uastc, Quality 128(缺省)
    Options.Quality = 2;          // 显式 DEFAULT 级别(47.47dB)
    auto Encoded = encodeBasis(Source, Options);
    REQUIRE(Encoded.has_value());
    CHECK(!Encoded->empty());

    auto Loaded = infra::texture::loadContainerFromMemory(*Encoded);
    REQUIRE(Loaded.has_value());
    CHECK_EQ(Loaded->Kind, infra::texture::EContainerKind::Ktx2);
    CHECK_EQ(Loaded->Width, 64u);
    CHECK_EQ(Loaded->Height, 64u);
    CHECK_EQ(Loaded->MipLevels, 1u);
    // UASTC 按 KTX2 规范以 scheme=NONE + DFD model UASTC 存储; infra 的
    // Supercompressed 判定已含 DFD model 检查(ContainerTexture.cpp),
    // 故 UASTC 正确报告 true(曾为 v1 语义缺口, 已修复)。
    CHECK(Loaded->Supercompressed);

    auto Pixels = decodeKtx2ToRgba8(*Encoded, 1u << 20);
    REQUIRE(Pixels.has_value());
    CHECK_EQ(Pixels->size(), Source.Pixels.size());
    CHECK(maxChannelError(*Pixels, Source.Pixels) <= 12);
}

TEST_CASE(UastcConstantColorRoundtrip)
{
    ImageBuffer const Source = makeConstant(32, 32, 200, 100, 50, 255);
    BasisEncodeOptions Options;
    Options.Quality = 2;
    auto Encoded = encodeBasis(Source, Options);
    REQUIRE(Encoded.has_value());

    auto Pixels = decodeKtx2ToRgba8(*Encoded, 1u << 20);
    REQUIRE(Pixels.has_value());
    CHECK_EQ(Pixels->size(), Source.Pixels.size());
    CHECK(maxChannelError(*Pixels, Source.Pixels) <= 8);
}

TEST_CASE(Etc1sGradientRoundtrip)
{
    ImageBuffer const Source = makeGradient(64, 64);
    BasisEncodeOptions Options;
    Options.Mode = EBasisMode::Etc1s;   // Quality 128 缺省
    auto Encoded = encodeBasis(Source, Options);
    REQUIRE(Encoded.has_value());

    auto Loaded = infra::texture::loadContainerFromMemory(*Encoded);
    REQUIRE(Loaded.has_value());
    CHECK_EQ(Loaded->Kind, infra::texture::EContainerKind::Ktx2);
    CHECK_EQ(Loaded->Width, 64u);
    CHECK_EQ(Loaded->Height, 64u);
    CHECK(Loaded->Supercompressed);   // ETC1S → KTX_SS_BASIS_LZ

    // 任务指定的验证通道: 经 infra::texture 读取像素
    auto Pixels = infra::texture::readKtxRgba8Pixels(*Encoded, 1u << 20);
    REQUIRE(Pixels.has_value());
    CHECK_EQ(Pixels->size(), Source.Pixels.size());
    CHECK(maxChannelError(*Pixels, Source.Pixels) <= 40);
}

TEST_CASE(UastcHandlesNonMultipleOf4And1x1)
{
    {   // 3x3: UASTC 无 4 倍数要求
        ImageBuffer const Source = makeConstant(3, 3, 10, 20, 30, 255);
        BasisEncodeOptions Options;
        Options.Quality = 1;
        auto Encoded = encodeBasis(Source, Options);
        REQUIRE(Encoded.has_value());

        auto Loaded = infra::texture::loadContainerFromMemory(*Encoded);
        REQUIRE(Loaded.has_value());
        CHECK_EQ(Loaded->Width, 3u);
        CHECK_EQ(Loaded->Height, 3u);

        auto Pixels = decodeKtx2ToRgba8(*Encoded, 1u << 20);
        REQUIRE(Pixels.has_value());
        CHECK_EQ(Pixels->size(), 36u);
        CHECK(maxChannelError(*Pixels, Source.Pixels) <= 8);
    }
    {   // 1x1: 最小尺寸
        ImageBuffer const Source = makeConstant(1, 1, 77, 88, 99, 255);
        BasisEncodeOptions Options;
        Options.Quality = 1;
        auto Encoded = encodeBasis(Source, Options);
        REQUIRE(Encoded.has_value());

        auto Loaded = infra::texture::loadContainerFromMemory(*Encoded);
        REQUIRE(Loaded.has_value());
        CHECK_EQ(Loaded->Width, 1u);
        CHECK_EQ(Loaded->Height, 1u);

        auto Pixels = decodeKtx2ToRgba8(*Encoded, 1u << 20);
        REQUIRE(Pixels.has_value());
        CHECK_EQ(Pixels->size(), 4u);
        CHECK(maxChannelError(*Pixels, Source.Pixels) <= 8);
    }
}

TEST_CASE(Etc1sRejectsNonMultipleOf4)
{
    ImageBuffer const Source = makeConstant(3, 3, 0, 0, 0, 255);
    BasisEncodeOptions Options;
    Options.Mode = EBasisMode::Etc1s;
    auto Result = encodeBasis(Source, Options);
    REQUIRE(!Result.has_value());
    CHECK(Result.error().find("etc1s") != std::string::npos);
    CHECK(Result.error().find("4 的倍数") != std::string::npos);
}

TEST_CASE(SrgbOptionRoundtrip)
{
    ImageBuffer const Source = makeConstant(16, 16, 180, 90, 45, 255);
    BasisEncodeOptions Options;
    Options.Quality = 2;
    Options.Srgb = true;
    auto Encoded = encodeBasis(Source, Options);
    REQUIRE(Encoded.has_value());

    // sRGB 为元数据 + 编码器选项: 像素值不转换, 恒定色往返误差极小
    auto Pixels = decodeKtx2ToRgba8(*Encoded, 1u << 20);
    REQUIRE(Pixels.has_value());
    CHECK_EQ(Pixels->size(), Source.Pixels.size());
    CHECK(maxChannelError(*Pixels, Source.Pixels) <= 8);
}

TEST_CASE(EncodeIsDeterministic)
{
    ImageBuffer const Source = makeGradient(32, 32);
    BasisEncodeOptions UastcOptions;
    UastcOptions.Quality = 2;
    BasisEncodeOptions Etc1sOptions;
    Etc1sOptions.Mode = EBasisMode::Etc1s;
    for (BasisEncodeOptions const& Options : {UastcOptions, Etc1sOptions}) {
        auto First = encodeBasis(Source, Options);
        auto Second = encodeBasis(Source, Options);
        REQUIRE(First.has_value());
        REQUIRE(Second.has_value());
        CHECK_EQ(First->size(), Second->size());
        CHECK(std::equal(First->begin(), First->end(), Second->begin()));
    }
}

TEST_CASE(AssetSystemRoundtrip)
{
    infra::asset::TranslatorRegistry Translators;
    infra::texture::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());

    ImageBuffer const Source = makeConstant(16, 16, 40, 120, 200, 255);
    BasisEncodeOptions Options;
    Options.Quality = 2;
    auto Encoded = encodeBasis(Source, Options);
    REQUIRE(Encoded.has_value());

    infra::asset::Asset AssetValue = infra::asset::Asset::fromBytes(
        infra::Url::parse("bake.ktx2"), infra::asset::EAssetType::TextureContainer,
        *Encoded);
    CHECK_EQ(AssetValue.type(), infra::asset::EAssetType::TextureContainer);
    CHECK_EQ(AssetValue.bytes().size(), Encoded->size());

    auto const* Texture = AssetValue.as<infra::texture::ContainerTexture>();
    REQUIRE(Texture != nullptr);
    CHECK_EQ(Texture->Kind, infra::texture::EContainerKind::Ktx2);
    CHECK_EQ(Texture->Width, 16u);
    CHECK_EQ(Texture->Height, 16u);
    CHECK_EQ(Texture->MipLevels, 1u);
}

TEST_CASE(EncodeRejectsInvalidImage)
{
    ImageBuffer Bad;
    Bad.Width = 4;
    Bad.Height = 4;   // Pixels 空 → 尺寸/像素不匹配
    BasisEncodeOptions Options;
    Options.Mode = EBasisMode::Etc1s;
    auto Result = encodeBasis(Bad, Options);
    REQUIRE(!Result.has_value());
    CHECK(Result.error().find("basis:") == 0);
}
