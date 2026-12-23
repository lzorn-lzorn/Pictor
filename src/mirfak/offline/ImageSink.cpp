// ImageSink.cpp — 内建图像输出(PPM / TGA, 零第三方依赖)。
// ============================================================================
//
// PPM(P6): 8bit RGB, 头 "P6\n<W> <H>\n255\n"; RGBA8 去 A 直通(修复 H6 注释:
//          字节编码由渲染目标决定 —— *_sRGB 目标硬件已编码, UNorm 目标为
//          线性值, sink 一律不转换); 浮点输入按线性 → sRGB 量化(clamp 到
//          [0,1] 后走 infra::detail::linearToSrgbByteFast, 非有限值按 0)。
// TGA: 未压缩真彩(类型 2), 32bpp BGRA, 18 字节头; 描述符 0x28 = 第 5 位
//      置位(自上而下)+ alpha 位深 8; 宽高 16 位小端, > 65535 报错拒绝。
// 写出契约(修复 H7): 打开/头/像素/fclose 全部检查返回值; 像素数据不足
// (本会静默截断)视为错误 —— stderr 报告并返回 false, 不抛异常。

#include <mirfak/offline/ImageSink.hpp>

#include <infra/math/Color.hpp> // infra::detail::linearToSrgbByteFast

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

    /** @brief 格式 → 每像素字节数(0 = 未知)。 */
    [[nodiscard]] uint32_t BytesPerPixel(EPixelFormat Format) noexcept
    {
        switch (Format) {
        case EPixelFormat::RGBA8_UNorm:   return 4;
        case EPixelFormat::RGBA32_Float:  return 16;
        case EPixelFormat::R32_Float:     return 4;
        }
        return 0;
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

    /** @brief fwrite 满额检查 + 失败诊断(返回 false = 写出失败)。 */
    bool WriteBytes(std::FILE* File, void const* Data, size_t Size, char const* Kind)
    {
        if (Size == 0) {
            return true;
        }
        if (std::fwrite(Data, 1, Size, File) != Size) {
            std::fprintf(stderr, "%s: 像素写出失败(设备满/IO 错误)\n", Kind);
            return false;
        }
        return true;
    }

} // namespace

bool PpmImageSink::write(std::string_view Path, uint32_t Width, uint32_t Height,
                         EPixelFormat Format, std::span<std::byte const> Pixels)
{
    // 修复 H7: 参数与数据量校验前置(不满足时不创建输出文件); 像素不足此前
    // 会静默截断成不完整图像。
    if (Width == 0 || Height == 0) {
        std::fprintf(stderr, "PpmImageSink: 宽/高为 0, 拒绝写出\n");
        return false;
    }
    uint32_t const Bpp = BytesPerPixel(Format);
    size_t const PixelCount = size_t(Width) * Height;
    if (Bpp == 0 || PixelCount > Pixels.size() / Bpp) {
        std::fprintf(stderr,
                     "PpmImageSink: 像素数据不足(%zu 字节 < %zu 像素 × %u 字节), 拒绝写出\n",
                     Pixels.size(), PixelCount, Bpp);
        return false;
    }

    std::FILE* const File = OpenForWrite(Path, "PpmImageSink");
    if (File == nullptr) {
        return false;
    }

    // 头: "P6\n<W> <H>\n255\n"
    if (std::fprintf(File, "P6\n%u %u\n255\n", Width, Height) < 0) {
        std::fprintf(stderr, "PpmImageSink: 头写出失败\n");
        std::fclose(File);
        return false;
    }

    // 逐行转换(RGB 3 字节/像素), 行缓冲避免逐字节 fputc 的系统调用压力。
    std::vector<std::byte> Row(size_t(Width) * 3);
    bool Ok = true;
    for (uint32_t Y = 0; Ok && Y < Height; ++Y) {
        std::byte const* const RowIn = Pixels.data() + size_t(Y) * Width * Bpp;
        std::byte* Out = Row.data();
        switch (Format) {
        case EPixelFormat::RGBA8_UNorm:
            for (uint32_t X = 0; X < Width; ++X) {
                std::byte const* const P = RowIn + size_t(X) * 4;
                *Out++ = P[0];   // R
                *Out++ = P[1];   // G
                *Out++ = P[2];   // B(去 A; 直通不转换)
            }
            break;
        case EPixelFormat::RGBA32_Float:
            for (uint32_t X = 0; X < Width; ++X) {
                float Channels[4];
                std::memcpy(Channels, RowIn + size_t(X) * 16, sizeof(Channels));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[0]));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[1]));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[2]));
            }
            break;
        case EPixelFormat::R32_Float:
            for (uint32_t X = 0; X < Width; ++X) {
                float Gray;
                std::memcpy(&Gray, RowIn + size_t(X) * 4, sizeof(Gray));
                std::byte const Byte = static_cast<std::byte>(QuantizeLinear(Gray));
                *Out++ = Byte;
                *Out++ = Byte;
                *Out++ = Byte;
            }
            break;
        }
        Ok = WriteBytes(File, Row.data(), Row.size(), "PpmImageSink");
    }
    if (!Ok) {
        std::fclose(File);
        return false;
    }
    if (std::fclose(File) != 0) {
        std::fprintf(stderr, "PpmImageSink: 关闭输出文件失败\n");
        return false;
    }
    return true;
}

bool TgaImageSink::write(std::string_view Path, uint32_t Width, uint32_t Height,
                         EPixelFormat Format, std::span<std::byte const> Pixels)
{
    // 修复 H7: 参数与数据量校验前置; TGA 头宽高为 16 位小端 —— > 65535
    // 静默截断会产出错误图像, 直接拒绝。
    if (Width == 0 || Height == 0) {
        std::fprintf(stderr, "TgaImageSink: 宽/高为 0, 拒绝写出\n");
        return false;
    }
    if (Width > 65535 || Height > 65535) {
        std::fprintf(stderr, "TgaImageSink: 宽高 %u×%u 超过 TGA 头 16 位上限 65535, 拒绝写出\n",
                     Width, Height);
        return false;
    }
    uint32_t const Bpp = BytesPerPixel(Format);
    size_t const PixelCount = size_t(Width) * Height;
    if (Bpp == 0 || PixelCount > Pixels.size() / Bpp) {
        std::fprintf(stderr,
                     "TgaImageSink: 像素数据不足(%zu 字节 < %zu 像素 × %u 字节), 拒绝写出\n",
                     Pixels.size(), PixelCount, Bpp);
        return false;
    }

    std::FILE* const File = OpenForWrite(Path, "TgaImageSink");
    if (File == nullptr) {
        return false;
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
    if (!WriteBytes(File, Header, sizeof(Header), "TgaImageSink")) {
        std::fclose(File);
        return false;
    }

    // 数据: BGRA 顺序(行序自上而下), 逐行转换写出。
    std::vector<std::byte> Row(size_t(Width) * 4);
    bool Ok = true;
    for (uint32_t Y = 0; Ok && Y < Height; ++Y) {
        std::byte const* const RowIn = Pixels.data() + size_t(Y) * Width * Bpp;
        std::byte* Out = Row.data();
        switch (Format) {
        case EPixelFormat::RGBA8_UNorm:
            for (uint32_t X = 0; X < Width; ++X) {
                std::byte const* const P = RowIn + size_t(X) * 4;
                *Out++ = P[2];   // B
                *Out++ = P[1];   // G
                *Out++ = P[0];   // R
                *Out++ = P[3];   // A(直通不转换)
            }
            break;
        case EPixelFormat::RGBA32_Float:
            for (uint32_t X = 0; X < Width; ++X) {
                float Channels[4];
                std::memcpy(Channels, RowIn + size_t(X) * 16, sizeof(Channels));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[2]));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[1]));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[0]));
                *Out++ = static_cast<std::byte>(QuantizeLinear(Channels[3]));
            }
            break;
        case EPixelFormat::R32_Float:
            for (uint32_t X = 0; X < Width; ++X) {
                float Gray;
                std::memcpy(&Gray, RowIn + size_t(X) * 4, sizeof(Gray));
                std::byte const Byte = static_cast<std::byte>(QuantizeLinear(Gray));
                *Out++ = Byte;
                *Out++ = Byte;
                *Out++ = Byte;
                *Out++ = static_cast<std::byte>(255);
            }
            break;
        }
        Ok = WriteBytes(File, Row.data(), Row.size(), "TgaImageSink");
    }
    if (!Ok) {
        std::fclose(File);
        return false;
    }
    if (std::fclose(File) != 0) {
        std::fprintf(stderr, "TgaImageSink: 关闭输出文件失败\n");
        return false;
    }
    return true;
}

} // namespace pictor::mirfak::offline
