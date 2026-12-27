// ============================================================================
// AudioAssetBinding.cpp — 音频资产集成实现(codec + 翻译器注册)
// ============================================================================
//
// 解耦方向与幂等契约见 AudioAssetBinding.hpp。codec 两向:
//   decode = AudioData::deserialize(负载) → infra::Any{AudioData}
//   encode = infra::Any 取 AudioData → serialize(供 Asset::fromNative/mutate)
// 任一方向失败返回诊断信息(Asset 状态机落 Failed, 可重试)。

#include <infra/asset/audiocook/AudioAssetBinding.hpp>

#include <infra/asset/Asset.hpp>
#include <infra/asset/audiocook/AudioData.hpp>
#include <infra/asset/audiocook/WavTranslator.hpp>

#include <memory>
#include <utility>

namespace infra::audio {

std::expected<infra::Any, std::string> AudioAssetCodec::decode(infra::asset::Asset const& InAsset)
{
    std::expected<AudioData, std::string> Data = AudioData::deserialize(InAsset.bytes());
    if (!Data) {
        return std::unexpected(std::move(Data.error()));
    }
    return infra::Any(std::in_place_type_t<AudioData>(), std::move(*Data));
}

std::expected<std::vector<std::byte>, std::string>
AudioAssetCodec::encode(infra::Any const& Native)
{
    AudioData const* Data = Native.castPtr<AudioData>();
    if (Data == nullptr) {
        return std::unexpected("audio codec: native object is not AudioData");
    }
    return Data->serialize();
}

void registerAudioAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                                   infra::asset::AssetCodecRegistry& Codecs)
{
    // 同类别/同 id 的二次注册被注册表拒绝 → 幂等。
    Codecs.registerCodec(infra::asset::EAssetType::Audio, std::make_unique<AudioAssetCodec>());
    Translators.add(std::make_unique<WavTranslator>());
}

} // namespace infra::audio
