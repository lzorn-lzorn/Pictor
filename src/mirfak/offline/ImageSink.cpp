// ImageSink.cpp — 内建图像输出(PPM / TGA, 零第三方依赖)。
// ============================================================================
//
// PPM(P6): 8bit RGB, 头 "P6\n<W> <H>\n255\n"; RGBA8 去 A 直通; 浮点输入
//          按线性 → sRGB 量化(clamp 到 [0,1] 后走 infra::detail::
//          linearToSrgbByteFast, 非有限值按 0)。
// TGA: 未压缩真彩(类型 2), 32bpp BGRA, 18 字节头; 描述符 0x28 = 第 5 位
//      置位(自上而下)+ alpha 位深 8。
// 路径写失败(无法打开)→ stderr 报告并返回, 不抛异常。

#include <mirfak/offline/ImageSink.hpp>

#include <infra/math/Color.hpp> // infra::detail::linearToSrgbByteFast

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace pictor::mirfak::offline {

namespace {

    /** @brief 线性分量 → 8bit sRGB(快速近似; 非有限值按 0)。 */
    [[nodiscard]] uint8_t QuantizeLinear(float Value) noexcept
    {
        if (!std::isfinite(Value)) {
            return 0;
        }
        return infra::detail::linearToSrgbByteFast(std::clamp(Value, 0.0f, 1.0f));
    }

    /**
     * @brief 打开二进制写文件; 失败返回 nullptr 并报告。
     */
    std::FILE* OpenForWrite(std::string_view Path, char const* Kind)
    {
        std::string const PathString(Path);
        std::FILE* const File = std::fopen(PathString.c_str(), "wb");
        if (File == nullptr) {
            std::fprintf(stderr, "%s: 无法打开输出文件 %s\n", Kind, PathString.c_str());
        }
        return File;
    }

} // namespace

void PpmImageSink::write(std::string_view Path, uint32_t Width, uint32_t Height,
                         EPixelFormat Format, std::span<std::byte const> Pixels)
{
    std::FILE* const File = OpenForWrite(Path, "PpmImageSink");
    if (File == nullptr) {
        return;
    }

    // 头: "P6\n<W> <H>\n255\n"
    std::fprintf(File, "P6\n%u %u\n255\n", Width, Height);

    size_t const PixelCount = size_t(Width) * Height;
    switch (Format) {
        case EPixelFormat::RGBA8_UNorm: {
            // RGBA8 → RGB(去 A)
            size_t const Count = std::min(PixelCount, Pixels.size() / 4);
            for (size_t I = 0; I < Count; ++I) {
                std::byte const* const Pixel = Pixels.data() + I * 4;
                std::fputc(std::to_integer<int>(Pixel[0]), File);
                std::fputc(std::to_integer<int>(Pixel[1]), File);
                std::fputc(std::to_integer<int>(Pixel[2]), File);
            }
            break;
        }
        case EPixelFormat::RGBA32_Float: {
            // 线性 HDR → sRGB 量化(每像素 16 字节)
            size_t const Count = std::min(PixelCount, Pixels.size() / 16);
            for (size_t I = 0; I < Count; ++I) {
                float Channels[4];
                std::memcpy(Channels, Pixels.data() + I * 16, sizeof(Channels));
                std::fputc(QuantizeLinear(Channels[0]), File);
                std::fputc(QuantizeLinear(Channels[1]), File);
                std::fputc(QuantizeLinear(Channels[2]), File);
            }
            break;
        }
        case EPixelFormat::R32_Float: {
            // 单通道 → 灰度(每像素 4 字节)
            size_t const Count = std::min(PixelCount, Pixels.size() / 4);
            for (size_t I = 0; I < Count; ++I) {
                float Gray;
                std::memcpy(&Gray, Pixels.data() + I * 4, sizeof(Gray));
                uint8_t const Byte = QuantizeLinear(Gray);
                std::fputc(Byte, File);
                std::fputc(Byte, File);
                std::fputc(Byte, File);
            }
            break;
        }
    }
    std::fclose(File);
}

void TgaImageSink::write(std::string_view Path, uint32_t Width, uint32_t Height,
                         EPixelFormat Format, std::span<std::byte const> Pixels)
{
    std::FILE* const File = OpenForWrite(Path, "TgaImageSink");
    if (File == nullptr) {
        return;
    }

    // 18 字节头: 未压缩真彩(类型 2), 32bpp, 自上而下(描述符 0x28)
    unsigned char Header[18] = {};
    Header[2]  = 2;                                    // 图像类型: 未压缩真彩
    Header[12] = static_cast<unsigned char>(Width & 0xFF);   // 宽(小端)
    Header[13] = static_cast<unsigned char>((Width >> 8) & 0xFF);
    Header[14] = static_cast<unsigned char>(Height & 0xFF);  // 高(小端)
    Header[15] = static_cast<unsigned char>((Height >> 8) & 0xFF);
    Header[16] = 32;                                   // 位深
    Header[17] = 0x28;                                 // 第 5 位 = 自上而下; 低 4 位 = alpha 8bit
    std::fwrite(Header, 1, sizeof(Header), File);

    // 数据: BGRA 顺序(行序自上而下)
    size_t const PixelCount = size_t(Width) * Height;
    switch (Format) {
        case EPixelFormat::RGBA8_UNorm: {
            size_t const Count = std::min(PixelCount, Pixels.size() / 4);
            for (size_t I = 0; I < Count; ++I) {
                std::byte const* const Pixel = Pixels.data() + I * 4;
                unsigned char const Bgra[4]{
                    static_cast<unsigned char>(Pixel[2]), // B
                    static_cast<unsigned char>(Pixel[1]), // G
                    static_cast<unsigned char>(Pixel[0]), // R
                    static_cast<unsigned char>(Pixel[3]), // A
                };
                std::fwrite(Bgra, 1, sizeof(Bgra), File);
            }
            break;
        }
        case EPixelFormat::RGBA32_Float: {
            size_t const Count = std::min(PixelCount, Pixels.size() / 16);
            for (size_t I = 0; I < Count; ++I) {
                float Channels[4];
                std::memcpy(Channels, Pixels.data() + I * 16, sizeof(Channels));
                unsigned char const Bgra[4]{
                    QuantizeLinear(Channels[2]),
                    QuantizeLinear(Channels[1]),
                    QuantizeLinear(Channels[0]),
                    QuantizeLinear(Channels[3]),
                };
                std::fwrite(Bgra, 1, sizeof(Bgra), File);
            }
            break;
        }
        case EPixelFormat::R32_Float: {
            size_t const Count = std::min(PixelCount, Pixels.size() / 4);
            for (size_t I = 0; I < Count; ++I) {
                float Gray;
                std::memcpy(&Gray, Pixels.data() + I * 4, sizeof(Gray));
                unsigned char const Byte = QuantizeLinear(Gray);
                unsigned char const Bgra[4]{Byte, Byte, Byte, 255};
                std::fwrite(Bgra, 1, sizeof(Bgra), File);
            }
            break;
        }
    }
    std::fclose(File);
}

} // namespace pictor::mirfak::offline
