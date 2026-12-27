// ============================================================================
// AudioData.cpp — 音频中间表示的 serde binary 序列化
// ============================================================================
//
// 载荷布局见 AudioData.hpp 头注释。实现要点:
//   * 复用 SerdeBinaryEngine(ESerdeBackend::Binary): 自描述、界内校验、
//     尾部多余字节拒绝 —— 任意输入不崩溃;
//   * deserialize 对四个字段逐一判型(int/uint 整数均接受, 收敛为 int64)
//     并做范围/对齐校验: 格式值域、采样率、声道数、PcmBytes 帧对齐;
//   * 未知多余字段宽容忽略(前向兼容), 缺失/类型错误显式拒绝。

#include <infra/asset/audiocook/AudioData.hpp>

#include <infra/serde/SerdeEngineFactory.hpp>

#include <limits>
#include <utility>

namespace infra::audio {

namespace {

inline constexpr size_t MaxChannels = 8;
inline constexpr uint32_t MaxSampleRate = 0xFFFF'FFFFu;

/** @brief 读对象整数字段(int 与 uint 标签均接受; 越界/缺失/类型错误返回 false)。 */
[[nodiscard]] bool readIntegerField(infra::SerdeADT const& Root, std::string_view Key,
                                    int64_t& Out) noexcept
{
    infra::SerdeADT const* Field = Root.find(Key);
    if (Field == nullptr) {
        return false;
    }
    if (Field->isInt()) {
        Out = Field->asInt();
        return true;
    }
    if (Field->isUint()) {
        uint64_t const Value = Field->asUint();
        if (Value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            return false;
        }
        Out = static_cast<int64_t>(Value);
        return true;
    }
    return false;
}

/** @brief 校验 IR 不变式(序列化前; Format=Unknown 不可落盘)。 */
[[nodiscard]] std::string validateInvariants(AudioData const& Data)
{
    if (Data.Format == EAudioFormat::Unknown) {
        return "audio serialize: format is unknown";
    }
    if (Data.SampleRate == 0) {
        return "audio serialize: sample rate is 0";
    }
    if (Data.Channels == 0 || Data.Channels > MaxChannels) {
        return "audio serialize: channel count out of range";
    }
    size_t const FrameBytes = static_cast<size_t>(Data.Channels) * Data.bytesPerSample();
    if (FrameBytes == 0 || (!Data.PcmBytes.empty() && Data.PcmBytes.size() % FrameBytes != 0)) {
        return "audio serialize: pcm bytes not frame-aligned";
    }
    return {};
}

} // namespace

size_t AudioData::bytesPerSample() const noexcept
{
    switch (Format) {
    case EAudioFormat::WavPcm8:   return 1;
    case EAudioFormat::WavPcm16:  return 2;
    case EAudioFormat::WavFloat32: return 4;
    case EAudioFormat::Unknown:   return 0;
    default:                       return 0;
    }
}

size_t AudioData::frameCount() const noexcept
{
    size_t const FrameBytes = static_cast<size_t>(Channels) * bytesPerSample();
    if (FrameBytes == 0 || PcmBytes.size() % FrameBytes != 0) {
        return 0;
    }
    return PcmBytes.size() / FrameBytes;
}

std::expected<std::vector<std::byte>, std::string> AudioData::serialize() const
{
    std::string const Violation = validateInvariants(*this);
    if (!Violation.empty()) {
        return std::unexpected(Violation);
    }

    infra::SerdeEngine* Engine = infra::getEngineFor(infra::ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("audio serialize: binary backend unavailable");
    }

    infra::SerdeObject Object;
    Object.reserve(4);
    Object.emplace_back(std::string("format"), infra::SerdeADT{static_cast<int64_t>(Format)});
    Object.emplace_back(std::string("sampleRate"),
                        infra::SerdeADT{static_cast<int64_t>(SampleRate)});
    Object.emplace_back(std::string("channels"), infra::SerdeADT{static_cast<int64_t>(Channels)});
    Object.emplace_back(std::string("pcm"),
                        infra::SerdeADT{infra::SerdeBinary(PcmBytes.begin(), PcmBytes.end())});
    return Engine->serializeBytes(infra::SerdeADT{std::move(Object)});
}

std::expected<AudioData, std::string>
AudioData::deserialize(std::span<std::byte const> Bytes) noexcept
{
    infra::SerdeEngine* Engine = infra::getEngineFor(infra::ESerdeBackend::Binary);
    if (Engine == nullptr) {
        return std::unexpected("audio deserialize: binary backend unavailable");
    }
    std::expected<infra::SerdeADT, std::string> Parsed = Engine->parseBytes(Bytes);
    if (!Parsed) {
        return std::unexpected("audio deserialize: " + std::move(Parsed.error()));
    }
    if (!Parsed->isObject()) {
        return std::unexpected("audio deserialize: root is not an object");
    }

    int64_t FormatValue = 0;
    if (!readIntegerField(*Parsed, "format", FormatValue) || FormatValue < 0
        || FormatValue > static_cast<int64_t>(EAudioFormat::WavFloat32)) {
        return std::unexpected("audio deserialize: field 'format' missing or out of range");
    }
    if (static_cast<EAudioFormat>(FormatValue) == EAudioFormat::Unknown) {
        return std::unexpected("audio deserialize: field 'format' is unknown");
    }

    int64_t SampleRateValue = 0;
    if (!readIntegerField(*Parsed, "sampleRate", SampleRateValue) || SampleRateValue <= 0
        || SampleRateValue > MaxSampleRate) {
        return std::unexpected("audio deserialize: field 'sampleRate' missing or out of range");
    }

    int64_t ChannelsValue = 0;
    if (!readIntegerField(*Parsed, "channels", ChannelsValue) || ChannelsValue <= 0
        || static_cast<uint64_t>(ChannelsValue) > MaxChannels) {
        return std::unexpected("audio deserialize: field 'channels' missing or out of range");
    }

    infra::SerdeADT const* PcmField = Parsed->find("pcm");
    if (PcmField == nullptr || !PcmField->isBinary()) {
        return std::unexpected("audio deserialize: field 'pcm' missing or not binary");
    }

    AudioData Result;
    Result.Format = static_cast<EAudioFormat>(FormatValue);
    Result.SampleRate = static_cast<uint32_t>(SampleRateValue);
    Result.Channels = static_cast<uint16_t>(ChannelsValue);
    infra::SerdeBinary const& Pcm = PcmField->asBinary();
    Result.PcmBytes.assign(Pcm.begin(), Pcm.end());

    size_t const FrameBytes = static_cast<size_t>(Result.Channels) * Result.bytesPerSample();
    if (FrameBytes == 0 || Result.PcmBytes.size() % FrameBytes != 0) {
        return std::unexpected("audio deserialize: pcm bytes not frame-aligned");
    }
    return Result;
}

} // namespace infra::audio
