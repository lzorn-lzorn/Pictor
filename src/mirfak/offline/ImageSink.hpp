#pragma once
// ============================================================================
// ImageSink.hpp — 图像输出(codec 注入点)
// ============================================================================
//
// mirfak 核心只依赖 infra → 内置 PPM/TGA 写入(零第三方依赖);
// PNG/EXR 等由外部模块(引擎资产层)实现 IImageSink 后注入。
//
// 写出契约(修复 H7): write 返回 bool —— 全部字节完整写出且无截断才返回
// true; 路径不可写/像素数据不足/头字段越界/写出错误均返回 false 并保留
// stderr 诊断, 不抛异常。

#include <cstdint>
#include <span>
#include <string_view>

namespace pictor::mirfak::offline {

enum class EPixelFormat : uint8_t
{
    // 8bit unorm 直通(sink 不转换): 字节编码由渲染目标格式决定 —— *_sRGB
    // 目标由硬件编码为 sRGB(与实时窗口一致), UNorm 目标为线性值原样写出。
    RGBA8_UNorm,
    // 线性 HDR(写出时按 sink 量化 linear→sRGB)。
    RGBA32_Float,
    // 单通道(深度/遮挡等调试输出)。
    R32_Float,
};

class IImageSink
{
public:
    virtual ~IImageSink() = default;

    /**
     * @brief 写出图像。
     * @param Pixels 紧密排列, 行序自上而下; RGBA8_UNorm 每像素 4 字节,
     *               RGBA32_Float 每像素 16 字节, R32_Float 每像素 4 字节。
     * @return true = 完整写出; false = 失败(见文件头契约)。
     */
    virtual bool write(std::string_view Path, uint32_t Width, uint32_t Height,
                       EPixelFormat Format, std::span<std::byte const> Pixels) = 0;
};

/** @brief PPM(P6): 8bit RGB; RGBA8 去 A 直通; 浮点输入做线性 → sRGB 量化。 */
class PpmImageSink final : public IImageSink
{
public:
    bool write(std::string_view Path, uint32_t Width, uint32_t Height,
               EPixelFormat Format, std::span<std::byte const> Pixels) override;
};

/** @brief TGA(未压缩 32bpp BGRA; 宽高 ≤ 65535, 超出报错拒绝)。 */
class TgaImageSink final : public IImageSink
{
public:
    bool write(std::string_view Path, uint32_t Width, uint32_t Height,
               EPixelFormat Format, std::span<std::byte const> Pixels) override;
};

} // namespace pictor::mirfak::offline
