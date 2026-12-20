// ============================================================================
// AssetBinding.cpp — 容器纹理资产集成实现
// ============================================================================

#include <infra/texture/AssetBinding.hpp>

#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/texture/ContainerTexture.hpp>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace infra::texture {

namespace {

/** @brief 容器纹理解码器: 负载字节(容器原始/转码后)→ ContainerTexture 元数据视图。 */
class ContainerTextureCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override
    {
        auto Texture = loadContainerFromMemory(InAsset.bytes());
        if (!Texture) {
            return std::unexpected(std::move(Texture.error()));
        }
        return infra::Any(std::in_place_type_t<ContainerTexture>(), std::move(*Texture));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const&) override
    {
        return std::unexpected("container encode: 未实现(v1 只校验/转码, 不重编码)");
    }
};

/** @brief 容器纹理源翻译器(KTX1/KTX2/DDS): 校验 + 模式化负载产出。 */
class ContainerTextureTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "container.builtin";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::asset::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override
    {
        // 魔数优先(KTX2 常见扩展名 .ktx2/.ktx; DDS 'DDS ')
        if (HeadBytes.size() >= 4) {
            bool KtxMagic = HeadBytes.size() >= 7
                && std::to_integer<uint8_t>(HeadBytes[0]) == 0xAB
                && std::to_integer<uint8_t>(HeadBytes[1]) == 0x4B
                && std::to_integer<uint8_t>(HeadBytes[2]) == 0x54
                && std::to_integer<uint8_t>(HeadBytes[3]) == 0x58;
            bool DdsMagic = std::to_integer<uint8_t>(HeadBytes[0]) == 0x44
                && std::to_integer<uint8_t>(HeadBytes[1]) == 0x53
                && std::to_integer<uint8_t>(HeadBytes[2]) == 0x44
                && std::to_integer<uint8_t>(HeadBytes[3]) == 0x20;
            if (KtxMagic || DdsMagic) {
                return true;
            }
        }
        std::string_view const Path = Source.path();
        size_t const Dot = Path.find_last_of('.');
        if (Dot == std::string_view::npos) {
            return false;
        }
        std::string_view const Ext = Path.substr(Dot + 1);
        for (std::string_view const Candidate :
             {std::string_view{"ktx"}, std::string_view{"ktx2"}, std::string_view{"dds"}}) {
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
                "container: source exceeds MaxSourceBytes"));
        }
        auto Texture = loadContainerFromMemory(Bytes);
        if (!Texture) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::TranslateFailed,
                infra::asset::EImportStage::Translate,
                "container: " + Texture.error()));
        }

        std::span<std::byte const> Payload = Bytes;   // 缺省: 透传
        std::vector<std::byte> TranscodeBuffer;       // 转码产物(本调用栈持有)
        std::string ModeText = "透传";
        switch (Context.Settings.TextureMode) {
        case infra::asset::ETextureImportMode::PassThrough:
            break;
        case infra::asset::ETextureImportMode::TranscodeRgba8: {
            auto Transcoded = transcodeKtxToRgba8(Bytes, Context.Limits.MaxTexturePixels);
            if (!Transcoded) {
                return std::unexpected(infra::asset::makeImportError(
                    infra::asset::EImportErrorCode::Unsupported,
                    infra::asset::EImportStage::Translate,
                    Transcoded.error()));
            }
            if (Transcoded->size() != Bytes.size()
                || !std::equal(Transcoded->begin(), Transcoded->end(), Bytes.begin())) {
                // 只有字节真正变化才说明发生了转码(纯 RGBA8 时原样返回)
                TranscodeBuffer = std::move(*Transcoded);
                Payload = TranscodeBuffer;
                ModeText = "转码 RGBA8";
            }
            break;
        }
        }
        Context.Diagnostics.push_back(
            "container: " + std::string(containerKindName(Texture->Kind)) + " "
            + std::to_string(Texture->Width) + "x" + std::to_string(Texture->Height)
            + ", mips " + std::to_string(Texture->MipLevels) + ", " + Texture->FormatName
            + (Texture->Supercompressed ? "(basis)" : "") + ", 模式: " + ModeText);
        return infra::asset::Asset::fromBytes(
            std::move(Source), infra::asset::EAssetType::TextureContainer, Payload);
    }
};

} // namespace

void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs)
{
    Codecs.registerCodec(TextureContainerAssetType, std::make_unique<ContainerTextureCodec>());
    Translators.add(std::make_unique<ContainerTextureTranslator>());
}

} // namespace infra::texture
