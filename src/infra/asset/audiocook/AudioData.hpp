#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AudioData.hpp — 格式无关的音频中间表示(infra/asset/audiocook 模块)
// ============================================================================
//
// [定位]
//   AudioData 是音频资产的"已解码 PCM"中间表示: 与 MeshData/MtlData 同层,
//   WAV 翻译器把 .wav 源字节翻译成它, 构建层序列化进 Asset 负载, 消费方
//   (音频子系统)经 AudioAssetCodec 解出。v1 只承载线性 PCM 样本:
//     8-bit 无符号 PCM / 16-bit 有符号 PCM(小端)/ 32-bit IEEE float。
//   Opus/MP3/FLAC 等压缩格式的转码为编码后端预留(见 WavAudio.hpp 扩展说明),
//   本 IR 不承载任何容器/压缩元数据 —— 那属于源格式知识, 封闭在翻译器内。
//
// [二进制封装(serde binary 后端, 小端)]
//   根对象 {format:int64, sampleRate:int64, channels:int64, pcm:binary}
//   —— 复用 infra::serde 的 SerdeBinaryEngine(确定性: 字段声明序 = 字节序,
//   全量界内校验)。无自定义魔数头: 语义版本由 codec 注册表与缓存键承载。
//
// [不变式]
//   PcmBytes.size() == frameCount × Channels × bytesPerSample(反序列化强制);
//   Format ∈ {WavPcm8, WavPcm16, WavFloat32}(Unknown 不可序列化);
//   SampleRate ∈ [1, 2^32-1]; Channels ∈ [1, 8]。
//
// [线程契约] 值语义; serialize/deserialize 为纯函数, 任意线程可调用。

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::audio {

/** @brief 音频样本格式(解码后 PCM 布局; 数值持久化兼容, 只增不改)。 */
enum class EAudioFormat : uint8_t {
    Unknown = 0,     // 未指定/不可用
    WavPcm8,         // 8-bit 无符号 PCM(0x80 = 静音)
    WavPcm16,        // 16-bit 有符号 PCM(小端)
    WavFloat32,      // 32-bit IEEE float(范围约定 [-1, 1])
};

/** @brief 格式名诊断文本(日志/错误消息用; 未知取值返回 "unknown")。 */
[[nodiscard]] constexpr std::string_view audioFormatName(EAudioFormat Format) noexcept
{
    using namespace std::string_view_literals;
    switch (Format) {
    case EAudioFormat::Unknown:   return "unknown"sv;
    case EAudioFormat::WavPcm8:   return "wavPcm8"sv;
    case EAudioFormat::WavPcm16:  return "wavPcm16"sv;
    case EAudioFormat::WavFloat32: return "wavFloat32"sv;
    default:                       return "unknown"sv;
    }
}

/**
 * @brief 格式无关的音频数据: 交错 PCM 样本(帧 = 每通道各一个样本)。
 * @note 样本字节序约定为小端; 帧内通道序即源文件声道序(不做重排)。
 */
struct PICTOR_CORE_API AudioData {
    EAudioFormat Format{EAudioFormat::Unknown};
    uint32_t SampleRate{0};       // 采样率 Hz(0 = 未指定)
    uint16_t Channels{0};         // 声道数(0 = 未指定; 有效 1..8)
    std::vector<std::byte> PcmBytes;   // 交错 PCM 原始字节

    /** @brief 单样本字节数(Unknown 返回 0)。 */
    [[nodiscard]] size_t bytesPerSample() const noexcept;

    /**
     * @brief 帧数 = 字节数 / 声道数 / 单样本字节数
     *        (除数为 0 或未对齐时返回 0, 不抛出)。
     */
    [[nodiscard]] size_t frameCount() const noexcept;

    /** @brief 序列化为 serde binary 负载(见头注释; 违反不变式返回诊断)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从 serde binary 负载反序列化(全量类型/范围/对齐校验)。 */
    [[nodiscard]] static std::expected<AudioData, std::string>
    deserialize(std::span<std::byte const> Bytes) noexcept;
};

} // namespace infra::audio
