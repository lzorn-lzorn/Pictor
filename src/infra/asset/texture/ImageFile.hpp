// ImageFile.hpp — 图片文件加载(RGBA8 CPU 缓冲; JPEG/PNG/BMP/GIF 等).
//
// 解码经 vendored stb_image(公共域单头); 职责边界: 只产出 RGBA8 像素与
// 尺寸, 不做 GPU 上传(由渲染端负责)。线程契约: 冷路径, 任意线程可读。

#pragma once
#include <infra/common/Export.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::texture {

struct ImageFile {
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Pixels;   // RGBA8, 长度 = Width * Height * 4
};

// 从文件解码(失败返回错误消息; 成功保证 Pixels 尺寸匹配).
[[nodiscard]] PICTOR_CORE_API std::expected<ImageFile, std::string> loadFromFile(std::string_view Path);

// 从内存解码(格式自识别).
[[nodiscard]] std::expected<ImageFile, std::string> loadFromMemory(std::span<uint8_t const> Bytes);

} // namespace infra::texture
