#pragma once

#include <infra/asset/audiocook/AudioData.hpp>
// ============================================================================
// WavAudio.hpp — RIFF/WAVE 容器解析与构建(infra/asset/audiocook 模块)
// ============================================================================
//
// [支持范围(v1)]
//   线性 PCM 的三种布局(WAVEFORMAT 结构, format tag 1/3):
//     tag 1(PCM)   + bits 8  → WavPcm8 (8-bit 无符号)
//     tag 1(PCM)   + bits 16 → WavPcm16(16-bit 有符号, 小端)
//     tag 3(FLOAT) + bits 32 → WavFloat32(32-bit IEEE float)
//   声道 1..8; 容器: "RIFF"…"WAVE" 内迭代 chunk, 认 "fmt " 与 "data",
//   未知 chunk(含 "LIST"/"fact")按尺寸跳过(奇数尺寸带 1 字节对齐垫片)。
//
// [拒绝路径(全量界内校验, 错误消息带文件偏移)]
//   头部截断/坏魔数; RIFF 声明尺寸超出文件; chunk 头截断; chunk 尺寸超出
//   文件; "data" 先于 "fmt "(顺序异常); fmt 尺寸不足; 不支持格式标签
//   (ADPCM/IMA/EXTENSIBLE 等, 消息 "unsupported wav format tag"); 不支持
//   位深; 声道数/采样率/blockAlign/byteRate 非法或不一致; data 尺寸非帧对齐。
//
// [扩展说明 —— 编码后端(显式不在 v1 范围)]
//   * Opus (RFC 7845 Ogg 封装): 引入 libopus 解码 → AudioData, 再按平台
//     转码 (如 WavPcm16); 容器知识放新翻译器 "opus.audio", 本模块只增
//     EAudioFormat 取值(数值只增不改, 载荷前向兼容)。
//   * MP3: 引入 mpg123/dr_mp3 解码; 有损源建议保留源字节为负载,
//     解码在运行时进行(与 Texture 直存源字节同模式), 或导入期转码。
//   * FLAC: dr_flac 解码 → WavPcm16/WavPcm24(若引入 24-bit IR);
//     FLAC 为无损, 亦可保留源字节透传。
//   以上均为"解码 → IR"方向; "IR → 编码"方向(引擎侧重编码出 WAV)由
//   buildWav 承担, 压缩编码器不在本模块承诺范围。
//
// [线程契约] 纯函数, 无静态可变状态; 任意线程可并发调用。

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::audio {

/**
 * @brief 解析 RIFF/WAVE 字节为 AudioData(交错 PCM)。
 * @param Bytes 完整文件字节(可为任意大小)
 * @return 解析成功 = AudioData; 失败 = 带偏移上下文的诊断信息
 */
[[nodiscard]] PICTOR_CORE_API std::expected<AudioData, std::string>
parseWav(std::span<std::byte const> Bytes);

/**
 * @brief 由 AudioData 构建标准 RIFF/WAVE 文件字节(往返写出器, 小端)。
 * @param Data 须满足 IR 不变式(格式/采样率/声道/帧对齐, 见 AudioData.hpp)
 * @return 构建成功 = 文件字节; 失败 = 诊断信息
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
buildWav(AudioData const& Data);

} // namespace infra::audio
