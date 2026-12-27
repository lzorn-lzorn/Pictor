#pragma once

#include <infra/asset/AssetCodec.hpp>
// ============================================================================
// AudioAssetBinding.hpp — infra::audio 与 infra::asset 的显式集成点
// ============================================================================
//
// [解耦方向]
//   infra::asset 不依赖任何音频解码知识; 本文件把音频资产的全部能力以
//   "显式注册"注入资产系统(EAssetType::Audio 的 codec + WAV 源翻译器):
//     Audio  负载 = AudioData serde 二进制; decode = 反序列化 → AudioData
//   (类别取值 EAssetType::Audio = 12 已在 AssetType.hpp 预留, 本模块只做
//   绑定, 不新增类别)。引擎/测试引导时自行调用 registerAudioAssetIntegration
//   —— 不依赖静态初始化顺序。
//
// [幂等] 重复调用安全: AssetCodecRegistry 拒绝同类别二次注册,
//   TranslatorRegistry 按 translatorId 去重。
//
// [扩展] Opus/MP3/FLAC 翻译器接入时在同一函数内追加注册(见 WavAudio.hpp
//   的扩展说明), codec 侧无需变化 —— 负载仍是 AudioData 二进制。

#include <infra/asset/translators/ITranslator.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <vector>

namespace infra::audio {

/** @brief Audio 类别解码器: 负载字节(AudioData 二进制) ↔ AudioData。 */
class PICTOR_CORE_API AudioAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override;

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override;
};

/**
 * @brief 显式注册音频资产集成(Audio codec + WAV 翻译器)。
 * @note 重复调用幂等; 注册须先于解码/翻译发生(模块初始化期, 单线程)。
 */
PICTOR_CORE_API void registerAudioAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                                                   infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::audio
