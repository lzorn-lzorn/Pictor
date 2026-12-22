#include <caelum/widgets/Image.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {
namespace {
uint8_t toByte(float Value) noexcept {
    return static_cast<uint8_t>(std::clamp(Value, 0.0f, 1.0f) * 255.0f + 0.5f);
}
} // namespace

Image::Image(uint32_t Width, uint32_t Height) : Width(Width), Height(Height) {
    if (Width > 0 && Height > 0) {
        Pixels.resize(static_cast<size_t>(Width) * Height * 4);
    }
}

void Image::clear(Color Value) {
    if (isEmpty()) {
        return;
    }
    const uint8_t R = toByte(Value.r()), G = toByte(Value.g()), B = toByte(Value.b()), A = toByte(Value.a());
    for (size_t I = 0; I < Pixels.size(); I += 4) {
        Pixels[I] = R;
        Pixels[I + 1] = G;
        Pixels[I + 2] = B;
        Pixels[I + 3] = A;
    }
    ++Version;   // 原地改像素 → 内容版本递增(评审 P1-1)
}

void Image::copyFrom(std::span<uint8_t const> Source) {
    if (Source.size() != static_cast<size_t>(Width) * Height * 4) {
        return;   // 尺寸不符忽略(错误模型: 调用方契约, 保持静默降级)
    }
    std::copy(Source.begin(), Source.end(), Pixels.begin());
    ++Version;   // 原地改像素 → 内容版本递增(评审 P1-1)
}

} // namespace caelum::ui
