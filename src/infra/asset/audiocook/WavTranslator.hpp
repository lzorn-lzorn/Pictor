#pragma once

#include <infra/asset/translators/ITranslator.hpp>
// ============================================================================
// WavTranslator.hpp — .wav 源格式翻译器(infra/asset/audiocook 模块)
// ============================================================================
//
// [职责]
//   RIFF/WAVE 源字节 → Asset(EAssetType::Audio, 负载 = AudioData 序列化)。
//   全部格式知识封闭在本翻译器内(语法与校验见 WavAudio.hpp): 管线其余
//   环节只见到格式无关的 AudioData 负载。
//
// [认领语义(handles)]
//   魔数优先: HeadBytes 前 12 字节为 "RIFF" + 尺寸 + "WAVE" 即认领
//   (HeadBytes 由 ImportService 截取, 最多 64 字节);
//   否则按扩展名 ".wav"(大小写不敏感)认领。
//
// [身份] translatorId = "wav.audio"(缓存键分量, 保持稳定);
//   version = 1(输出字节变化必须递增)。
//
// [限额] translate 入口自检 Bytes.size() ≤ Limits.MaxSourceBytes;
//   入口检查 Stop 协作取消。实现无静态可变状态, 可重入、可并行。

#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace infra::audio {

/** @brief WAV 源翻译器: 解析校验 + AudioData 负载产出。 */
class PICTOR_CORE_API WavTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override;

    [[nodiscard]] uint32_t version() const noexcept override;

    [[nodiscard]] bool handles(infra::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override;
};

} // namespace infra::audio
