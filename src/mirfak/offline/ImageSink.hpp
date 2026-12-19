#pragma once
// ============================================================================
// ImageSink.hpp — 图像输出(codec 注入点)
// ============================================================================
//
// mirfak 核心只依赖 infra → 内置 PPM/TGA 写入(零第三方依赖);
// PNG/EXR 等由外部模块(引擎资产层)实现 IImageSink 后注入。

#include <cstdint>
#include <span>
#include <string_view>

namespace pictor::mirfak::offline {

enum class EPixelFormat : uint8_t
{
    RGBA8_UNorm,     // 8bit sRGB 编码
    RGBA32_Float,    // 线性 HDR(写入时按 sink 量化)
    R32_Float,       // 单通道(深度/遮挡等调试输出)
};

class IImageSink
{
public:
    virtual ~IImageSink() = default;

    /**
     * @brief 写出图像。
     * @param Pixels 紧密排列, 行序自上而下; RGBA32_Float 每像素 16 字节。
     */
    virtual void write(std::string_view Path, uint32_t Width, uint32_t Height,
                       EPixelFormat Format, std::span<std::byte const> Pixels) = 0;
};

/** @brief PPM(P6): 8bit RGB; 浮点输入做线性 → sRGB 量化。 */
class PpmImageSink final : public IImageSink
{
public:
    void write(std::string_view Path, uint32_t Width, uint32_t Height,
               EPixelFormat Format, std::span<std::byte const> Pixels) override;
};

/** @brief TGA(未压缩 32bpp BGRA)。 */
class TgaImageSink final : public IImageSink
{
public:
    void write(std::string_view Path, uint32_t Width, uint32_t Height,
               EPixelFormat Format, std::span<std::byte const> Pixels) override;
};

} // namespace pictor::mirfak::offline
