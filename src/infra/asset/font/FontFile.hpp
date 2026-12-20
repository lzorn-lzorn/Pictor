#pragma once
// ============================================================================
// FontFile.hpp — 字体文件封装(infra/asset 模块)
// ============================================================================
//
// 与 infra::texture::ImageFile 同构: 只做"格式自识别 + 结构校验 + 原始字节
// 承载", 不做字体解析 —— 度量/轮廓/整形/光栅化属于引擎文字子系统
// (FreeType / HarfBuzz), 见 infra/platform/font/IFontManager.hpp 的职责边界。
// Bytes 保留原始字体文件字节, 供字体引擎直接打开; 校验只回答
// "这是不是结构完整的字体文件、哪种格式", 拒绝截断/伪造头。
//
// [识别规则(字体容器均大端)]
//   Ttf/Otf  sfnt   : 0x00010000 / 'true'(Apple) / 'OTTO' @0; u16 numTables @4;
//                     表目录 12 + n*16, 每条 offset/length 逐条界内校验
//   Ttc      'ttcf' : u32 numFonts @8; 字体偏移表 12 + n*4 界内校验
//   Woff     'wOFF' : u16 numTables @12; 表目录 44 + n*20, offset/compLength
//                     逐条界内校验
//   Woff2    'wOF2' : u16 numTables @12; 压缩表体, 只做头部界内校验
//   FontFile::NumTables: 单字体格式为表数量; Ttc 为集合内字体数。
//
// [线程契约] 冷路径, 任意线程可读(纯函数 + 值返回)。

#include <infra/common/Export.hpp>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

/** @brief 字体容器格式。 */
enum class EFontFormat : uint8_t {
    Unknown,   // 未识别/未校验
    Ttf,       // TrueType(0x00010000 / 'true')
    Otf,       // OpenType with CFF('OTTO')
    Ttc,       // TrueType Collection('ttcf')
    Woff,      // Web Open Font Format('wOFF')
    Woff2,     // Web Open Font Format 2('wOF2', Brotli 压缩表体)
};

/** @brief 字体文件的封装视图(字节 + 格式 + 表数)。 */
struct FontFile {
    EFontFormat Format{EFontFormat::Unknown};
    uint16_t NumTables{0};   // 单字体=表数量; Ttc=集合内字体数
    std::vector<uint8_t> Bytes;   // 原始字体文件字节
};

/**
 * @brief 从内存做字体格式识别 + 结构校验(失败返回诊断信息)。
 * @note 成功的 FontFile::Bytes 与入参逐字节一致(无变换、无拷贝裁剪之外的处理)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<FontFile, std::string>
loadFontFromMemory(std::span<uint8_t const> Bytes) noexcept;

/** @brief 格式名的诊断文本("ttf"/"otf"/"ttc"/"woff"/"woff2"/"unknown")。 */
[[nodiscard]] constexpr std::string_view fontFormatName(EFontFormat Format) noexcept
{
    using namespace std::string_view_literals;
    switch (Format) {
    case EFontFormat::Ttf:   return "ttf"sv;
    case EFontFormat::Otf:   return "otf"sv;
    case EFontFormat::Ttc:   return "ttc"sv;
    case EFontFormat::Woff:  return "woff"sv;
    case EFontFormat::Woff2: return "woff2"sv;
    default:                 return "unknown"sv;
    }
}

} // namespace infra::asset
