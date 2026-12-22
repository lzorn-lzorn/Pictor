// Image.hpp — CPU 侧 RGBA8 图片(ImageWidget 的数据源; __ui Image 的收编).
//
// 命名依据 devnote; 像素缓冲长度 = Width * Height * 4(RGBA8 直通 alpha).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Math.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API Image {
public:
    Image() = default;
    Image(uint32_t Width, uint32_t Height);

    [[nodiscard]] uint32_t width() const noexcept { return Width; }
    [[nodiscard]] uint32_t height() const noexcept { return Height; }
    [[nodiscard]] bool isEmpty() const noexcept { return Width == 0 || Height == 0 || Pixels.empty(); }

    // RGBA8 像素缓冲(长度 = Width * Height * 4).
    [[nodiscard]] std::span<uint8_t> pixels() noexcept { return Pixels; }
    [[nodiscard]] std::span<uint8_t const> pixels() const noexcept { return Pixels; }

    // 内容版本(评审 2026-12-22 P1-1): 每次 clear/copyFrom 原地改像素即递增,
    // 供 ImageWidget 探测"原地改图"以触发纹理重传(此前不变式无保护).
    [[nodiscard]] uint64_t version() const noexcept { return Version; }

    // 用单一颜色填充整张图片(线性 RGBA → 8-bit 量化).
    void clear(Color Value);

    // 拷贝像素(长度须为 Width * Height * 4).
    void copyFrom(std::span<uint8_t const> Source);

private:
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Pixels;
    uint64_t Version{0};
};

} // namespace caelum::ui
