// ============================================================================
// WavTranslator.cpp — WAV 源翻译器实现
// ============================================================================
//
// 契约见 WavTranslator.hpp。流程:
//   限额/取消自检 → parseWav(全部格式校验) → AudioData 序列化 →
//   Asset(EAssetType::Audio) 封装(finishLoad 计算内容身份/补发 Id)。
// 失败路径: 超限 → LimitExceeded; 解析/序列化/封装失败 → TranslateFailed,
// 消息保留底层带偏移的诊断原文。

#include <infra/asset/audiocook/WavTranslator.hpp>

#include <infra/asset/audiocook/AudioData.hpp>
#include <infra/asset/audiocook/WavAudio.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ResourceLimits.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace infra::audio {

std::string_view WavTranslator::getTranslatorId() const noexcept
{
    return "wav.audio";
}

uint32_t WavTranslator::version() const noexcept
{
    return 1;
}

bool WavTranslator::handles(infra::Url const& Source,
                            std::span<std::byte const> HeadBytes) const noexcept
{
    // 魔数优先: "RIFF"…"WAVE"(12 字节足够判别; HeadBytes 最多 64 字节)
    if (HeadBytes.size() >= 12) {
        bool RiffMagic = std::to_integer<uint8_t>(HeadBytes[0]) == 'R'
            && std::to_integer<uint8_t>(HeadBytes[1]) == 'I'
            && std::to_integer<uint8_t>(HeadBytes[2]) == 'F'
            && std::to_integer<uint8_t>(HeadBytes[3]) == 'F';
        bool WaveMagic = std::to_integer<uint8_t>(HeadBytes[8]) == 'W'
            && std::to_integer<uint8_t>(HeadBytes[9]) == 'A'
            && std::to_integer<uint8_t>(HeadBytes[10]) == 'V'
            && std::to_integer<uint8_t>(HeadBytes[11]) == 'E';
        if (RiffMagic && WaveMagic) {
            return true;
        }
    }
    // 扩展名 ".wav"(大小写不敏感)
    std::string_view const Path = Source.path();
    size_t const Dot = Path.find_last_of('.');
    if (Dot == std::string_view::npos) {
        return false;
    }
    std::string_view const Ext = Path.substr(Dot + 1);
    if (Ext.size() != 3) {
        return false;
    }
    char Lower[3] = {};
    for (size_t Index = 0; Index < 3; ++Index) {
        char Ch = Ext[Index];
        Lower[Index] = Ch >= 'A' && Ch <= 'Z' ? static_cast<char>(Ch - 'A' + 'a') : Ch;
    }
    return Lower[0] == 'w' && Lower[1] == 'a' && Lower[2] == 'v';
}

std::expected<infra::asset::Asset, infra::asset::ImportError>
WavTranslator::translate(infra::Url Source, std::span<std::byte const> Bytes,
                         infra::asset::TranslateContext const& Context)
{
    if (Context.Stop.stop_requested()) {
        return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::Cancelled, .Stage = infra::asset::EImportStage::Translate, .Message = "wav.audio: cancelled" });
    }
    if (Bytes.size() > Context.Limits.MaxSourceBytes) {
        return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::LimitExceeded, .Stage = infra::asset::EImportStage::Translate, .Message = "wav.audio: source exceeds MaxSourceBytes" });
    }

    std::expected<AudioData, std::string> Parsed = parseWav(Bytes);
    if (!Parsed) {
        return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::TranslateFailed, .Stage = infra::asset::EImportStage::Translate, .Message = "wav.audio: " + std::move(Parsed.error()) });
    }

    std::expected<std::vector<std::byte>, std::string> Blob = Parsed->serialize();
    if (!Blob) {
        return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::TranslateFailed, .Stage = infra::asset::EImportStage::Translate, .Message = "wav.audio: AudioData 序列化失败: " + std::move(Blob.error()) });
    }

    infra::asset::Asset Result(std::move(Source), infra::asset::EAssetType::Audio);
    std::expected<void, std::string> Finished = Result.finishLoad(std::move(*Blob));
    if (!Finished) {
        return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::TranslateFailed, .Stage = infra::asset::EImportStage::Translate, .Message = "wav.audio: 资产封装失败: " + std::move(Finished.error()) });
    }

    Context.Diagnostics.push_back("wav.audio: " + std::string(audioFormatName(Parsed->Format))
                                  + " " + std::to_string(Parsed->SampleRate) + "Hz "
                                  + std::to_string(Parsed->Channels) + "ch "
                                  + std::to_string(Parsed->frameCount()) + " frames");
    return Result;
}

} // namespace infra::audio
