// ImageAssetTests.cpp — 图像资产集成: PNG 解码往返、垃圾字节拒绝、限额.

#include "TestHarness.hpp"

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/asset/texture/AssetBinding.hpp>
#include <infra/asset/texture/ImageFile.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

// 1×1 透明 PNG(公共域示例字节; 经 base64 解码后逐字节校验)
inline constexpr std::string_view OneByOnePngBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg==";

[[nodiscard]] std::vector<std::byte> decodeBase64(std::string_view Text)
{
    static constexpr std::array<int8_t, 256> Table = [] {
        std::array<int8_t, 256> T{};
        T.fill(-1);
        char const* Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int Index = 0; Index < 64; ++Index) {
            T[static_cast<unsigned char>(Alphabet[Index])] = static_cast<int8_t>(Index);
        }
        return T;
    }();

    std::vector<std::byte> Out;
    uint32_t Accumulator = 0;
    int Bits = 0;
    for (char const Ch : Text) {
        if (Ch == '=' || Ch == '\n' || Ch == '\r') {
            continue;
        }
        int8_t const Value = Table[static_cast<unsigned char>(Ch)];
        REQUIRE(Value >= 0);
        Accumulator = (Accumulator << 6) | static_cast<uint32_t>(Value);
        Bits += 6;
        if (Bits >= 8) {
            Bits -= 8;
            Out.push_back(static_cast<std::byte>((Accumulator >> Bits) & 0xFFu));
        }
    }
    return Out;
}

/** @brief 图像集成装配(翻译器 + 服务; 无缓存/数据库)。 */
struct ImageFixture {
    TranslatorRegistry Translators;
    std::unique_ptr<ImportService> Service;

    ImageFixture()
    {
        infra::texture::registerAssetIntegration(Translators, AssetCodecRegistry::instance());
        Service = std::make_unique<ImportService>(ImportServiceConfig{
            &Translators, nullptr, nullptr, PipelineConfig::defaults(), {}});
    }
};

} // namespace

TEST_CASE(ImagePngImportsAndDecodes)
{
    ImageFixture Fixture;
    std::vector<std::byte> const Png = decodeBase64(OneByOnePngBase64);

    ImportRequest Request;
    Request.Source = infra::url::Url::parse("icon.png");
    auto const Result = Fixture.Service->importBytes(Request, Png);
    REQUIRE(Result.has_value());
    // Image 已并入 Texture: 图像源导入统一产出 Texture 类别
    CHECK_EQ(Result->AssetValue.type(), EAssetType::Texture);

    infra::texture::ImageFile const* Image = Result->AssetValue.as<infra::texture::ImageFile>();
    REQUIRE(Image != nullptr);
    CHECK_EQ(Image->Width, 1u);
    CHECK_EQ(Image->Height, 1u);
    CHECK_EQ(Image->Pixels.size(), 4u);   // RGBA8
}

TEST_CASE(TextureDirectLoadSharesCodec)
{
    ImageFixture Fixture;
    std::vector<std::byte> const Png = decodeBase64(OneByOnePngBase64);

    // 直载路径(绕过导入): Texture 负载 = PNG 字节, 解码到 RGBA8
    Asset Texture = Asset::fromBytes(infra::url::Url::parse("albedo.png"), EAssetType::Texture, Png);
    infra::texture::ImageFile const* Image = Texture.as<infra::texture::ImageFile>();
    REQUIRE(Image != nullptr);
    CHECK_EQ(Image->Width, 1u);
}

TEST_CASE(ImageGarbageBytesRejectedAtTranslate)
{
    ImageFixture Fixture;
    std::vector<std::byte> const Garbage = {std::byte{1}, std::byte{2}, std::byte{3}};

    ImportRequest Request;
    Request.Source = infra::url::Url::parse("bad.png");
    auto const Result = Fixture.Service->importBytes(Request, Garbage);
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
}

TEST_CASE(ImageGarbageBytesRejectedAtDecode)
{
    // 绕过翻译器(负载直接注入): 解码路径同样拒绝
    std::vector<std::byte> const Garbage = {std::byte{1}, std::byte{2}, std::byte{3}};
    Asset AssetValue = Asset::fromBytes(infra::url::Url::parse("bad.png"), EAssetType::Texture, Garbage);
    CHECK(AssetValue.as<infra::texture::ImageFile>() == nullptr);
    CHECK(AssetValue.state() == EAssetState::Failed);
    CHECK(!AssetValue.error().empty());
}

TEST_CASE(ImagePixelLimitEnforced)
{
    ImageFixture Fixture;
    std::vector<std::byte> const Png = decodeBase64(OneByOnePngBase64);
    Fixture.Service = std::make_unique<ImportService>(ImportServiceConfig{
        &Fixture.Translators, nullptr, nullptr, PipelineConfig::defaults(),
        ResourceLimits{.MaxTexturePixels = 0}});   // 0 像素上限 → 任何图超限

    ImportRequest Request;
    Request.Source = infra::url::Url::parse("icon.png");
    auto const Result = Fixture.Service->importBytes(Request, Png);
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::LimitExceeded);
}
