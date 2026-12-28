// ============================================================================
// AssetBinding.cpp — 纹理资产集成实现(源图 + 容器)
// ============================================================================
//
// 一个模块两条导入路径:
//   * 源图(png/jpg/webp/avif…): stb 解码校验 → Asset(Texture, 原始字节负载)
//   * 容器(ktx/ktx2/dds)      : libktx/自研头解析校验 → Asset(TextureContainer,
//     透传或 basis→RGBA8 转码负载; 模式见 ImportSettings::TextureMode)
// 类别 → 含义的映射与解码产物类型均归本模块(infra::texture)所有。

#include <infra/asset/texture/AssetBinding.hpp>

#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/asset/texture/ContainerTexture.hpp>
#include <infra/asset/texture/ImageFile.hpp>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace infra::texture{
namespace{
// ============================ 源图路径 =======================================

/** @brief Texture 解码器: 负载字节(原始编码) → ImageFile(RGBA8, stb)。 */
class ImageAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const &InAsset) override {
        auto Image = loadFromMemory(std::span<uint8_t const>(
                                                             reinterpret_cast<uint8_t const *>(InAsset.bytes().data()),
                                                             InAsset.bytes().size()));
        if (!Image) {
            return std::unexpected(std::move(Image.error()));
        }
        return infra::Any(std::in_place_type_t<ImageFile>(), std::move(*Image));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const &) override {
        // RGBA8 → 压缩源格式的再编码不在本模块职责(导入方向单向)。
        return std::unexpected("texture encode: 未实现(v1 只解码)");
    }
};

/** @brief 图像源翻译器: 解码校验(尺寸/像素限额)后保留原始字节为负载。 */
class ImageSourceTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override {
        return "texture.image";
    }

    [[nodiscard]] uint32_t version() const noexcept override {
        return 1;
    }

    [[nodiscard]] bool handles(infra::Url const &         Source,
                               std::span<std::byte const> HeadBytes) const noexcept override {
        (void) HeadBytes; // stb 自识别格式, 此处按扩展名认领
        std::string_view const Path = Source.path();
        size_t const           Dot  = Path.find_last_of('.');
        if (Dot == std::string_view::npos) {
            return false;
        }
        std::string_view const            Ext          = Path.substr(Dot + 1);
        static constexpr std::string_view Extensions[] = {
            "png",
            "jpg",
            "jpeg",
            "bmp",
            "gif",
            "webp",
            "tga",
            "hdr",
            "avif",
        };
        for (std::string_view const Candidate: Extensions) {
            if (Ext.size() != Candidate.size()) {
                continue;
            }
            bool Match = true;
            for (size_t Index = 0; Index < Ext.size(); ++Index) {
                char Left  = Ext[Index];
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
    translate(infra::Url                            Source,
              std::span<std::byte const>            Bytes,
              infra::asset::TranslateContext const &Context) override {
        if (Bytes.size() > Context.Limits.MaxSourceBytes) {
            return std::unexpected(infra::asset::ImportError{
                                       .Code    = infra::asset::EImportErrorCode::LimitExceeded,
                                       .Stage   = infra::asset::EImportStage::Translate,
                                       .Message = "texture.image: source exceeds MaxSourceBytes"
                                   });
        }
        auto Image = loadFromMemory(std::span<uint8_t const>(
                                                             reinterpret_cast<uint8_t const *>(Bytes.data()),
                                                             Bytes.size()));
        if (!Image) {
            return std::unexpected(infra::asset::ImportError{
                                       .Code    = infra::asset::EImportErrorCode::TranslateFailed,
                                       .Stage   = infra::asset::EImportStage::Translate,
                                       .Message = "texture.image: " + Image.error()
                                   });
        }
        size_t const Pixels = static_cast<size_t>(Image->Width) * Image->Height;
        if (Pixels > Context.Limits.MaxTexturePixels
            || Image->Pixels.size() > Context.Limits.MaxTextureBytes) {
            return std::unexpected(infra::asset::ImportError{
                                       .Code    = infra::asset::EImportErrorCode::LimitExceeded,
                                       .Stage   = infra::asset::EImportStage::Translate,
                                       .Message = "texture.image: 像素数/字节数超过上限"
                                   });
        }
        Context.Diagnostics.push_back(
                                      "texture.image: " + std::to_string(Image->Width) + "x" + std::to_string(Image->Height)
                                      + " RGBA8, 校验通过");
        return infra::asset::Asset::fromBytes(
                                              std::move(Source),
                                              infra::asset::EAssetType::Texture,
                                              Bytes);
    }
};

// ============================ 容器路径 =======================================

/** @brief 容器纹理解码器: 负载字节(容器原始/转码后)→ ContainerTexture 元数据视图。 */
class ContainerTextureCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const &InAsset) override {
        auto Texture = loadContainerFromMemory(InAsset.bytes());
        if (!Texture) {
            return std::unexpected(std::move(Texture.error()));
        }
        return infra::Any(std::in_place_type_t<ContainerTexture>(), std::move(*Texture));
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const &) override {
        return std::unexpected("container encode: 未实现(v1 只校验/转码, 不重编码)");
    }
};

/** @brief 容器纹理源翻译器(KTX1/KTX2/DDS): 校验 + 模式化负载产出。 */
class ContainerTextureTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override {
        return "texture.container";
    }

    [[nodiscard]] uint32_t version() const noexcept override {
        return 1;
    }

    [[nodiscard]] bool handles(infra::Url const &         Source,
                               std::span<std::byte const> HeadBytes) const noexcept override {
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
        size_t const           Dot  = Path.find_last_of('.');
        if (Dot == std::string_view::npos) {
            return false;
        }
        std::string_view const Ext = Path.substr(Dot + 1);
        for (std::string_view const Candidate:
             {std::string_view{"ktx"}, std::string_view{"ktx2"}, std::string_view{"dds"}}) {
            if (Ext.size() != Candidate.size()) {
                continue;
            }
            bool Match = true;
            for (size_t Index = 0; Index < Ext.size(); ++Index) {
                char Left  = Ext[Index];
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
    translate(infra::Url                            Source,
              std::span<std::byte const>            Bytes,
              infra::asset::TranslateContext const &Context) override {
        if (Bytes.size() > Context.Limits.MaxSourceBytes) {
            return std::unexpected(infra::asset::ImportError{
                                       .Code    = infra::asset::EImportErrorCode::LimitExceeded,
                                       .Stage   = infra::asset::EImportStage::Translate,
                                       .Message = "texture.container: source exceeds MaxSourceBytes"
                                   });
        }
        auto Texture = loadContainerFromMemory(Bytes);
        if (!Texture) {
            return std::unexpected(infra::asset::ImportError{
                                       .Code    = infra::asset::EImportErrorCode::TranslateFailed,
                                       .Stage   = infra::asset::EImportStage::Translate,
                                       .Message = "texture.container: " + Texture.error()
                                   });
        }

        std::span<std::byte const> Payload = Bytes; // 缺省: 透传
        std::vector<std::byte>     TranscodeBuffer; // 转码产物(本调用栈持有)
        std::string                ModeText = "透传";
        switch (Context.Settings.TextureMode) {
            case infra::asset::ETextureImportMode::PassThrough:
                break;
            case infra::asset::ETextureImportMode::TranscodeRgba8: {
                auto Transcoded = transcodeKtxToRgba8(Bytes, Context.Limits.MaxTexturePixels);
                if (!Transcoded) {
                    return std::unexpected(infra::asset::ImportError{
                                               .Code    = infra::asset::EImportErrorCode::Unsupported,
                                               .Stage   = infra::asset::EImportStage::Translate,
                                               .Message = Transcoded.error()
                                           });
                }
                if (Transcoded->size() != Bytes.size()
                    || !std::equal(Transcoded->begin(), Transcoded->end(), Bytes.begin())) {
                    // 只有字节真正变化才说明发生了转码(纯 RGBA8 时原样返回)
                    TranscodeBuffer = std::move(*Transcoded);
                    Payload         = TranscodeBuffer;
                    ModeText        = "转码 RGBA8";
                }
                break;
            }
        }
        Context.Diagnostics.push_back(
                                      "texture.container: " + std::string(containerKindName(Texture->Kind)) + " "
                                      + std::to_string(Texture->Width) + "x" + std::to_string(Texture->Height)
                                      + ", mips " + std::to_string(Texture->MipLevels) + ", " + Texture->FormatName
                                      + (Texture->Supercompressed ? "(basis)" : "") + ", 模式: " + ModeText);
        return infra::asset::Asset::fromBytes(
                                              std::move(Source),
                                              infra::asset::EAssetType::TextureContainer,
                                              Payload);
    }
};
} // namespace

void registerAssetIntegration(infra::asset::TranslatorRegistry &Translators,
                              infra::asset::AssetCodecRegistry &Codecs) {
    // 两个类别各自独立 codec 实例; 重复调用被注册表拒绝 → 幂等。
    Codecs.registerCodec(TextureAssetType, std::make_unique<ImageAssetCodec>());
    Codecs.registerCodec(TextureContainerAssetType, std::make_unique<ContainerTextureCodec>());
    Translators.add(std::make_unique<ImageSourceTranslator>());
    Translators.add(std::make_unique<ContainerTextureTranslator>());
}
} // namespace infra::texture
