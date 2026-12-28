// ImageFile.hpp — 图片文件加载(RGBA8 CPU 缓冲).
//
// 支持格式: JPEG/JPG(经 stb_image)、PNG(经 stb_image)、BMP(经 stb_image)、
// WEBP(经 vendored libwebp)、SVG(经 vendored lunasvg, 可指定光栅化尺寸)。
// 职责边界: 只产出 RGBA8 像素与尺寸, 不做 GPU 上传(由渲染端负责)。
// 线程契约: 冷路径, 任意线程可读。

#pragma once
#include <infra/common/Export.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::texture{
struct ImageFile {
    uint32_t             Width{0};
    uint32_t             Height{0};
    std::vector<uint8_t> Pixels; // RGBA8, 长度 = Width * Height * 4
};

/**
 * @brief 加载选项; SVG 为矢量格式, 需要目标光栅尺寸(缺省取文档固有尺寸).
 */
struct ImageLoadOptions {
    uint32_t SvgWidth{0};  ///< SVG 光栅化宽度, px; 0 = 文档固有尺寸
    uint32_t SvgHeight{0}; ///< SVG 光栅化高度, px; 0 = 按 SvgWidth 等比(两者均 0 = 固有)
};

// 从文件解码(失败返回错误消息; 成功保证 Pixels 尺寸匹配).
[[nodiscard]] PICTOR_CORE_API std::expected<ImageFile, std::string> loadFromFile(
    std::string_view        Path,
    ImageLoadOptions const &Options = {});

// 从内存解码(格式自识别; SVG 亦按 Options 光栅化).
[[nodiscard]] std::expected<ImageFile, std::string> loadFromMemory(
    std::span<uint8_t const> Bytes,
    ImageLoadOptions const & Options = {});
} // namespace infra::texture
