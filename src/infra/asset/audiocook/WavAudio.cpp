// ============================================================================
// WavAudio.cpp — RIFF/WAVE 解析与构建实现
// ============================================================================
//
// 格式与支持范围见 WavAudio.hpp。实现要点:
//   * 全部多字节字段显式小端读写(无结构体 memcpy, 无对齐假设);
//   * 解析在 RIFF 声明范围内迭代 chunk, 每步界内校验, 错误带偏移;
//   * 奇数 chunk 尺寸的对齐垫片只在"文件内确实存在"时跳过(截断容忍);
//   * 构建路径字节序/填充与解析严格互逆 —— 往返字节恒等。

#include <infra/asset/audiocook/WavAudio.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace infra::audio {

namespace {

inline constexpr size_t RiffSizePrefix = 8;     // RIFF 声明尺寸不含 "RIFF"+尺寸字段本身
inline constexpr size_t RiffChunkStart = 12;    // 首个 chunk 偏移: "RIFF"+u32+"WAVE" 之后
inline constexpr size_t ChunkHeaderSize = 8;    // 四字 ID + u32 尺寸
inline constexpr uint16_t MinFmtSize = 16;     // WAVEFORMAT 最小尺寸
inline constexpr uint16_t MaxChannels = 8;
inline constexpr uint16_t TagPcm = 1;
inline constexpr uint16_t TagFloat = 3;

[[nodiscard]] uint16_t readU16LE(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    return static_cast<uint16_t>(std::to_integer<uint16_t>(Bytes[Offset])
           | (std::to_integer<uint16_t>(Bytes[Offset + 1]) << 8));
}

[[nodiscard]] uint32_t readU32LE(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    return std::to_integer<uint32_t>(Bytes[Offset])
         | (std::to_integer<uint32_t>(Bytes[Offset + 1]) << 8)
         | (std::to_integer<uint32_t>(Bytes[Offset + 2]) << 16)
         | (std::to_integer<uint32_t>(Bytes[Offset + 3]) << 24);
}

void appendU16LE(std::vector<std::byte>& Out, uint16_t Value)
{
    Out.push_back(static_cast<std::byte>(Value & 0xFFu));
    Out.push_back(static_cast<std::byte>(Value >> 8));
}

void appendU32LE(std::vector<std::byte>& Out, uint32_t Value)
{
    Out.push_back(static_cast<std::byte>(Value & 0xFFu));
    Out.push_back(static_cast<std::byte>((Value >> 8) & 0xFFu));
    Out.push_back(static_cast<std::byte>((Value >> 16) & 0xFFu));
    Out.push_back(static_cast<std::byte>(Value >> 24));
}

void appendFourCC(std::vector<std::byte>& Out, std::string_view Id)
{
    for (char const Ch : Id) {
        Out.push_back(static_cast<std::byte>(Ch));
    }
}

/** @brief 偏移处四字 ID 匹配(越界返回 false)。 */
[[nodiscard]] bool chunkIs(std::span<std::byte const> Bytes, size_t Offset,
                           std::string_view Id) noexcept
{
    if (Offset + 4 > Bytes.size()) {
        return false;
    }
    for (size_t Index = 0; Index < 4; ++Index) {
        if (std::to_integer<char>(Bytes[Offset + Index]) != Id[Index]) {
            return false;
        }
    }
    return true;
}

/** @brief 偏移处四字 ID 文本(调用方保证 Offset+4 在界内)。 */
[[nodiscard]] std::string chunkIdText(std::span<std::byte const> Bytes, size_t Offset) noexcept
{
    std::string Out(4, '\0');
    for (size_t Index = 0; Index < 4; ++Index) {
        Out[Index] = std::to_integer<char>(Bytes[Offset + Index]);
    }
    return Out;
}

} // namespace

std::expected<AudioData, std::string> parseWav(std::span<std::byte const> Bytes)
{
    if (Bytes.size() < RiffChunkStart) {
        return std::unexpected("wav: truncated header at offset " + std::to_string(Bytes.size()));
    }
    if (!chunkIs(Bytes, 0, "RIFF")) {
        return std::unexpected("wav: bad RIFF magic at offset 0");
    }
    if (!chunkIs(Bytes, 8, "WAVE")) {
        return std::unexpected("wav: bad WAVE magic at offset 8");
    }
    // RIFF 声明尺寸 = 从 offset 8("WAVE" 及全部 chunk)到文件尾的字节数,
    // 不含前 8 字节("RIFF"+尺寸字段): 界内判定为 RiffSize + 8 <= 文件大小。
    uint32_t const RiffSize = readU32LE(Bytes, 4);
    if (RiffSize > Bytes.size() - RiffSizePrefix) {
        return std::unexpected("wav: RIFF size " + std::to_string(RiffSize)
                               + " exceeds file at offset 4");
    }
    // 迭代范围 = RIFF 声明范围(其后多余字节容忍为外部垃圾, 不参与解析)
    size_t const End = static_cast<size_t>(RiffSize) + RiffSizePrefix;

    bool HaveFmt = false;
    bool HaveData = false;
    uint16_t FormatTag = 0;
    uint16_t Channels = 0;
    uint16_t BitsPerSample = 0;
    uint16_t BlockAlign = 0;
    uint32_t SampleRate = 0;
    uint32_t ByteRate = 0;
    size_t DataOffset = 0;
    uint32_t DataSize = 0;

    size_t Cursor = RiffChunkStart;
    while (Cursor + ChunkHeaderSize <= End) {
        std::string const Id = chunkIdText(Bytes, Cursor);
        uint32_t const Size = readU32LE(Bytes, Cursor + 4);
        size_t const BodyOffset = Cursor + ChunkHeaderSize;
        if (Size > End - BodyOffset) {
            return std::unexpected("wav: chunk '" + Id + "' size " + std::to_string(Size)
                                   + " exceeds file at offset "
                                   + std::to_string(Cursor + 4));
        }
        if (Id == "fmt ") {
            if (Size < MinFmtSize) {
                return std::unexpected("wav: fmt chunk too small at offset "
                                       + std::to_string(Cursor));
            }
            FormatTag = readU16LE(Bytes, BodyOffset);
            Channels = readU16LE(Bytes, BodyOffset + 2);
            SampleRate = readU32LE(Bytes, BodyOffset + 4);
            ByteRate = readU32LE(Bytes, BodyOffset + 8);
            BlockAlign = readU16LE(Bytes, BodyOffset + 12);
            BitsPerSample = readU16LE(Bytes, BodyOffset + 14);
            HaveFmt = true;
        } else if (Id == "data") {
            if (!HaveFmt) {
                return std::unexpected("wav: data chunk before fmt at offset "
                                       + std::to_string(Cursor));
            }
            DataOffset = BodyOffset;
            DataSize = Size;
            HaveData = true;
            break;   // data 即负载; 其后 chunk(LIST 等)不再参与
        }
        // 未知 chunk(含 LIST/fact)按声明尺寸跳过; 奇数尺寸的对齐垫片
        // 只在文件内确实存在时跳过(截断文件在垫片处结束不报错, 由后续
        // "missing data chunk" 兜底)。
        size_t Next = BodyOffset + static_cast<size_t>(Size);
        if ((Size & 1u) != 0 && Next < End) {
            ++Next;
        }
        Cursor = Next;
    }

    if (!HaveFmt) {
        return std::unexpected("wav: missing fmt chunk");
    }
    if (!HaveData) {
        return std::unexpected("wav: missing data chunk");
    }

    // 格式标签 → IR 格式(其余标签显式拒绝, 不静默降级)
    EAudioFormat Format = EAudioFormat::Unknown;
    if (FormatTag == TagPcm) {
        if (BitsPerSample == 8) {
            Format = EAudioFormat::WavPcm8;
        } else if (BitsPerSample == 16) {
            Format = EAudioFormat::WavPcm16;
        } else {
            return std::unexpected("wav: unsupported bits per sample "
                                   + std::to_string(BitsPerSample) + " for PCM");
        }
    } else if (FormatTag == TagFloat) {
        if (BitsPerSample == 32) {
            Format = EAudioFormat::WavFloat32;
        } else {
            return std::unexpected("wav: unsupported bits per sample "
                                   + std::to_string(BitsPerSample) + " for float");
        }
    } else {
        return std::unexpected("wav: unsupported wav format tag " + std::to_string(FormatTag));
    }
    if (Channels == 0 || Channels > MaxChannels) {
        return std::unexpected("wav: unsupported channel count " + std::to_string(Channels));
    }
    if (SampleRate == 0) {
        return std::unexpected("wav: invalid sample rate 0");
    }
    uint32_t const ExpectedBlockAlign =
        static_cast<uint32_t>(Channels) * static_cast<uint32_t>(Format == EAudioFormat::WavPcm8 ? 1
                                                               : Format == EAudioFormat::WavPcm16 ? 2
                                                                                                  : 4);
    if (BlockAlign != ExpectedBlockAlign) {
        return std::unexpected("wav: blockAlign " + std::to_string(BlockAlign)
                               + " inconsistent with layout (expected "
                               + std::to_string(ExpectedBlockAlign) + ")");
    }
    // 64 位乘法防极端采样率下 u32 回绕
    uint64_t const ExpectedByteRate = static_cast<uint64_t>(SampleRate) * BlockAlign;
    if (ExpectedByteRate > 0xFFFF'FFFFull
        || ByteRate != static_cast<uint32_t>(ExpectedByteRate)) {
        return std::unexpected("wav: byteRate " + std::to_string(ByteRate)
                               + " inconsistent with sample rate/blockAlign");
    }
    if (DataSize % BlockAlign != 0) {
        return std::unexpected("wav: data size " + std::to_string(DataSize)
                               + " not frame-aligned at offset " + std::to_string(DataOffset));
    }

    AudioData Result;
    Result.Format = Format;
    Result.SampleRate = SampleRate;
    Result.Channels = Channels;
    Result.PcmBytes.assign(Bytes.begin() + static_cast<ptrdiff_t>(DataOffset),
                           Bytes.begin() + static_cast<ptrdiff_t>(DataOffset + DataSize));
    return Result;
}

std::expected<std::vector<std::byte>, std::string> buildWav(AudioData const& Data)
{
    if (Data.Format == EAudioFormat::Unknown) {
        return std::unexpected("buildWav: format is unknown");
    }
    if (Data.SampleRate == 0) {
        return std::unexpected("buildWav: sample rate is 0");
    }
    if (Data.Channels == 0 || Data.Channels > MaxChannels) {
        return std::unexpected("buildWav: channel count out of range");
    }
    size_t const BytesPerSample = Data.bytesPerSample();
    size_t const FrameBytes = static_cast<size_t>(Data.Channels) * BytesPerSample;
    if (FrameBytes == 0 || (!Data.PcmBytes.empty() && Data.PcmBytes.size() % FrameBytes != 0)) {
        return std::unexpected("buildWav: pcm bytes not frame-aligned");
    }
    constexpr uint64_t MaxRiffPayload = 0xFFFF'FFFFull - 36;
    if (Data.PcmBytes.size() > MaxRiffPayload) {
        return std::unexpected("buildWav: pcm data too large for RIFF container");
    }

    uint16_t const FormatTag = Data.Format == EAudioFormat::WavFloat32 ? TagFloat : TagPcm;
    uint16_t const Bits = Data.Format == EAudioFormat::WavPcm8     ? 8
                          : Data.Format == EAudioFormat::WavPcm16 ? 16
                                                                   : 32;
    uint16_t const BlockAlign = static_cast<uint16_t>(FrameBytes);
    // 64 位乘法防极端采样率下 byteRate 回绕(解析侧会校验一致, 写出必须自洽)
    uint64_t const ByteRate64 = static_cast<uint64_t>(Data.SampleRate) * BlockAlign;
    if (ByteRate64 > 0xFFFF'FFFFull) {
        return std::unexpected("buildWav: byte rate overflows RIFF u32 field");
    }
    uint32_t const ByteRate = static_cast<uint32_t>(ByteRate64);
    uint32_t const DataSize = static_cast<uint32_t>(Data.PcmBytes.size());
    uint32_t const RiffSize = 36 + DataSize;

    std::vector<std::byte> Out;
    Out.reserve(44 + Data.PcmBytes.size());
    appendFourCC(Out, "RIFF");
    appendU32LE(Out, RiffSize);
    appendFourCC(Out, "WAVE");
    appendFourCC(Out, "fmt ");
    appendU32LE(Out, MinFmtSize);
    appendU16LE(Out, FormatTag);
    appendU16LE(Out, Data.Channels);
    appendU32LE(Out, Data.SampleRate);
    appendU32LE(Out, ByteRate);
    appendU16LE(Out, BlockAlign);
    appendU16LE(Out, Bits);
    appendFourCC(Out, "data");
    appendU32LE(Out, DataSize);
    Out.insert(Out.end(), Data.PcmBytes.begin(), Data.PcmBytes.end());
    return Out;
}

} // namespace infra::audio
