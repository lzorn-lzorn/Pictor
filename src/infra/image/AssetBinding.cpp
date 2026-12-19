// ============================================================================
// AssetBinding.cpp — infra::image 资产集成实现
// ============================================================================

#include <infra/image/AssetBinding.hpp>

#include <infra/asset/ImportError.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/image/ImageFile.hpp>

#include <memory>
#include <string>
#include <utility>

namespace infra::image {

namespace {

/** @brief Image/Texture 解码器: 负载字节(原始编码) → ImageFile(RGBA8)。 */
class ImageAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override
    {
        auto Image = loadFromMemory(std::span<uint8_t const>(
            reinterpret_cast<uint8_t const*>(InAsset.bytes().data()), InAsset.bytes().size()));
        if (!Image) {
            return std::unexpected(std::move(Image.error()));
        }
        return infra::Any(std::in_place_type_t<ImageFile>(), std::move(*Image));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const&) override
    {
        // RGBA8 → 压缩源格式的再编码不在本模块职责(导入方向单向)。
        return std::unexpected("image encode: 未实现(v1 只解码)");
    }
};

/** @brief 图像源翻译器: 解码校验(尺寸/像素限额)后保留原始字节为负载。 */
class ImageSourceTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "image.builtin";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::asset::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override
    {
        (void)HeadBytes;   // stb 自识别格式, 此处按扩展名认领
        std::string_view const Path = Source.path();
        size_t const Dot = Path.find_last_of('.');
        if (Dot == std::string_view::npos) {
            return false;
        }
        std::string_view const Ext = Path.substr(Dot + 1);
        static constexpr std::string_view Extensions[] = {
            "png", "jpg", "jpeg", "bmp", "gif", "webp", "tga", "hdr", "avif",
        };
        for (std::string_view const Candidate : Extensions) {
            if (Ext.size() != Candidate.size()) {
                continue;
            }
            bool Match = true;
            for (size_t Index = 0; Index < Ext.size(); ++Index) {
                char Left = Ext[Index];
                char Right = Candidate[Index];
                if (Left >= 'A' && Left <= 'Z') {
                    Left = static_cast<char>(Left - 'A' + 'a');
                }
                if (Right >= 'A' && Right <= 'Z') {
                    Right = static_cast<char>(Right - 'A' + 'a');
                }
                if (Left != Right) {
                    Match = false;
                    break;
                }
            }
            if (Match) {
                return true;
            }
        }
        return false;
    }

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::asset::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override
    {
        if (Bytes.size() > Context.Limits.MaxSourceBytes) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::LimitExceeded,
                infra::asset::EImportStage::Translate,
                "image: source exceeds MaxSourceBytes"));
        }
        auto Image = loadFromMemory(std::span<uint8_t const>(
            reinterpret_cast<uint8_t const*>(Bytes.data()), Bytes.size()));
        if (!Image) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::TranslateFailed,
                infra::asset::EImportStage::Translate,
                "image: " + Image.error()));
        }
        size_t const Pixels = static_cast<size_t>(Image->Width) * Image->Height;
        if (Pixels > Context.Limits.MaxTexturePixels
            || Image->Pixels.size() > Context.Limits.MaxTextureBytes) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::LimitExceeded,
                infra::asset::EImportStage::Translate,
                "image: 像素数/字节数超过上限"));
        }
        Context.Diagnostics.push_back(
            "image: " + std::to_string(Image->Width) + "x" + std::to_string(Image->Height)
            + " RGBA8, 校验通过");
        return infra::asset::Asset::fromBytes(
            std::move(Source), infra::asset::EAssetType::Image, Bytes);
    }
};

} // namespace

void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs)
{
    // 每类独立实例(注册表持有所有权); 重复调用被注册表拒绝 → 幂等。
    Codecs.registerCodec(ImageAssetType, std::make_unique<ImageAssetCodec>());
    Codecs.registerCodec(TextureAssetType, std::make_unique<ImageAssetCodec>());
    Translators.add(std::make_unique<ImageSourceTranslator>());
}

} // namespace infra::image
