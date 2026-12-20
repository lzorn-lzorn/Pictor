// ============================================================================
// FontFile.cpp — 字体文件封装实现: 格式识别 + SFNT 结构校验
// ============================================================================
//
// 只做头部解析, 不进入表体语义; 全部多字节读取按大端(字体容器约定)显式
// 组装, 不受平台端序影响。校验原则: 任何越界/截断即拒绝, 保证通过校验的
// FontFile 交给字体引擎时不会因头部腐坏而越界崩溃。

#include <infra/asset/font/FontFile.hpp>

#include <cstddef>
#include <string>

namespace infra::asset {

namespace {

// ---- 大端读取(显式逐字节, 无对齐/端序假设) ----
[[nodiscard]] uint16_t readU16BE(std::span<uint8_t const> S, size_t Off) noexcept
{
    return static_cast<uint16_t>((static_cast<uint16_t>(S[Off]) << 8) | S[Off + 1]);
}

[[nodiscard]] uint32_t readU32BE(std::span<uint8_t const> S, size_t Off) noexcept
{
    return (static_cast<uint32_t>(S[Off]) << 24) | (static_cast<uint32_t>(S[Off + 1]) << 16)
         | (static_cast<uint32_t>(S[Off + 2]) << 8) | static_cast<uint32_t>(S[Off + 3]);
}

[[nodiscard]] constexpr uint32_t tag(char A, char B, char C, char D) noexcept
{
    return (static_cast<uint32_t>(static_cast<uint8_t>(A)) << 24)
         | (static_cast<uint32_t>(static_cast<uint8_t>(B)) << 16)
         | (static_cast<uint32_t>(static_cast<uint8_t>(C)) << 8)
         | static_cast<uint32_t>(static_cast<uint8_t>(D));
}

[[nodiscard]] constexpr uint32_t TagTrue = tag('t', 'r', 'u', 'e');   // Apple TrueType
[[nodiscard]] constexpr uint32_t TagOtto = tag('O', 'T', 'T', 'O');   // OpenType CFF
[[nodiscard]] constexpr uint32_t TagTtcf = tag('t', 't', 'c', 'f');   // 集合
[[nodiscard]] constexpr uint32_t TagWoff = tag('w', 'O', 'F', 'F');
[[nodiscard]] constexpr uint32_t TagWof2 = tag('w', 'O', 'F', '2');

/** @brief 界内校验(offset, length) 对; u64 运算防溢出。 */
[[nodiscard]] bool inBounds(size_t Size, uint32_t Offset, uint32_t Length) noexcept
{
    uint64_t const Off = Offset;
    uint64_t const Len = Length;
    return Off <= Size && Len <= Size - Off;
}

} // namespace

std::expected<FontFile, std::string>
loadFontFromMemory(std::span<uint8_t const> Bytes) noexcept
{
    FontFile Result;

    // ① 全部格式至少需要 12 字节头部(WOFF/WOFF2 更长, 分支内再收紧)
    if (Bytes.size() < 12) {
        return std::unexpected("font: truncated header");
    }
    uint32_t const Signature = readU32BE(Bytes, 0);

    // ② 按签名分派
    if (Signature == 0x00010000u || Signature == TagTrue || Signature == TagOtto) {
        // sfnt: 表目录 12 + n*16, 逐条界内校验
        uint16_t const NumTables = readU16BE(Bytes, 4);
        if (NumTables == 0) {
            return std::unexpected("font: sfnt with no tables");
        }
        uint64_t const DirSize = 12ull + static_cast<uint64_t>(NumTables) * 16;
        if (DirSize > Bytes.size()) {
            return std::unexpected("font: truncated table directory");
        }
        for (uint16_t I = 0; I < NumTables; ++I) {
            size_t const Off = 12 + static_cast<size_t>(I) * 16;
            uint32_t const TableOffset = readU32BE(Bytes, Off + 8);
            uint32_t const TableLength = readU32BE(Bytes, Off + 12);
            if (!inBounds(Bytes.size(), TableOffset, TableLength)) {
                return std::unexpected("font: table out of bounds");
            }
        }
        Result.Format = (Signature == TagOtto) ? EFontFormat::Otf : EFontFormat::Ttf;
        Result.NumTables = NumTables;
    } else if (Signature == TagTtcf) {
        // TTC: 字体偏移表 12 + n*4, 界内校验
        uint32_t const NumFonts = readU32BE(Bytes, 8);
        if (NumFonts == 0) {
            return std::unexpected("font: collection with no fonts");
        }
        uint64_t const DirSize = 12ull + static_cast<uint64_t>(NumFonts) * 4;
        if (DirSize > Bytes.size()) {
            return std::unexpected("font: truncated collection offset table");
        }
        Result.Format = EFontFormat::Ttc;
        Result.NumTables = static_cast<uint16_t>(NumFonts > 0xFFFFu ? 0xFFFFu : NumFonts);
    } else if (Signature == TagWoff) {
        if (Bytes.size() < 44) {
            return std::unexpected("font: truncated woff header");
        }
        uint16_t const NumTables = readU16BE(Bytes, 12);
        if (NumTables == 0) {
            return std::unexpected("font: woff with no tables");
        }
        uint64_t const DirSize = 44ull + static_cast<uint64_t>(NumTables) * 20;
        if (DirSize > Bytes.size()) {
            return std::unexpected("font: truncated woff table directory");
        }
        for (uint16_t I = 0; I < NumTables; ++I) {
            size_t const Off = 44 + static_cast<size_t>(I) * 20;
            uint32_t const TableOffset = readU32BE(Bytes, Off + 4);
            uint32_t const CompLength = readU32BE(Bytes, Off + 8);
            if (!inBounds(Bytes.size(), TableOffset, CompLength)) {
                return std::unexpected("font: woff table out of bounds");
            }
        }
        Result.Format = EFontFormat::Woff;
        Result.NumTables = NumTables;
    } else if (Signature == TagWof2) {
        if (Bytes.size() < 48) {
            return std::unexpected("font: truncated woff2 header");
        }
        uint16_t const NumTables = readU16BE(Bytes, 12);
        uint32_t const TotalCompressedSize = readU32BE(Bytes, 20);
        uint64_t const TailSize = Bytes.size() - 48;
        if (TotalCompressedSize > TailSize) {
            return std::unexpected("font: woff2 compressed size out of bounds");
        }
        Result.Format = EFontFormat::Woff2;
        Result.NumTables = NumTables;   // 压缩表体, 表记录不可逐条界内校验
    } else {
        return std::unexpected("font: unrecognized signature");
    }

    // ③ 承载原始字节(与入参逐字节一致)
    Result.Bytes.assign(Bytes.begin(), Bytes.end());
    return Result;
}

} // namespace infra::asset
