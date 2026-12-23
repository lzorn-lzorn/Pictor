// ============================================================================
// ImageSinkTests.cpp — 图像写出(H7/H6)字节级单测(纯 CPU)
// ============================================================================
//
// 覆盖:
//   PPM 头 "P6\n<W> <H>\n255\n" 与 RGBA8 去 A 直通像素字节;
//   RGBA32_Float 线性 → sRGB 量化(与 infra::detail::linearToSrgbByteFast 同源);
//   TGA 18 字节头(类型 2 / 小端宽高 / 位深 32 / 描述符 0x28)与 BGRA 字节序;
//   H7: 像素数据不足拒绝写出(返回 false 且不创建文件)、路径不可写返回 false、
//       TGA 宽高 > 65535 拒绝。
// 临时文件写到当前目录, 用例结束删除。
//
// 链接依赖: MirfakOffline 的 ImageSink.cpp(仅 infra 依赖, 无 GPU)。

#include "TestHarness.hpp"

#include <mirfak/offline/ImageSink.hpp>

#include <infra/math/Color.hpp>   // infra::detail::linearToSrgbByteFast(量化同源)

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace pictor::mirfak::offline;

namespace {

// 当前目录下临时文件/目录名(用例结束删除)。
constexpr char const* PpmPath = "ui_ppm_test.ppm";
constexpr char const* TgaPath = "ui_tga_test.tga";
constexpr char const* DirPath = "ui_sink_test_dir";

[[nodiscard]] std::vector<unsigned char> ReadFileBytes(std::string_view Path)
{
    std::ifstream In(std::string(Path), std::ios::binary);
    if (!In) {
        return {};
    }
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(In)),
                                      std::istreambuf_iterator<char>());
}

[[nodiscard]] uint8_t ByteAt(std::vector<unsigned char> const& Bytes, size_t Index)
{
    REQUIRE(Index < Bytes.size());
    return static_cast<uint8_t>(Bytes[Index]);
}

} // namespace

// ============================================================================
// PPM
// ============================================================================

TEST_CASE(PpmRgba8HeaderAndPassthroughPixels)
{
    // 2×2 RGBA8: 行序自上而下, 逐像素去 A 直通(修复 H6 注释: UNorm 直通
    // 不转换)。
    std::byte const Pixels[] = {
        std::byte{10},  std::byte{20},  std::byte{30},  std::byte{255},  // (0,0)
        std::byte{40},  std::byte{50},  std::byte{60},  std::byte{128},  // (1,0)
        std::byte{70},  std::byte{80},  std::byte{90},  std::byte{0},    // (0,1)
        std::byte{100}, std::byte{110}, std::byte{120}, std::byte{1},    // (1,1)
    };
    PpmImageSink Sink;
    REQUIRE(Sink.write(PpmPath, 2, 2, EPixelFormat::RGBA8_UNorm, Pixels));

    std::vector<unsigned char> const Bytes = ReadFileBytes(PpmPath);
    std::filesystem::remove(PpmPath);
    // 头: "P6\n" + "2 2\n" + "255\n" = 3+4+4 = 11 字节(评审修正: 原断言按 12 计算, 差一)
    CHECK_EQ(Bytes.size(), size_t(11 + 2 * 2 * 3));
    std::string_view const Head(reinterpret_cast<char const*>(Bytes.data()), 11);
    CHECK(Head == std::string_view("P6\n2 2\n255\n"));
    // 像素: RGB 顺序, A 丢弃
    CHECK_EQ(ByteAt(Bytes, 11 + 0), 10u);
    CHECK_EQ(ByteAt(Bytes, 11 + 1), 20u);
    CHECK_EQ(ByteAt(Bytes, 11 + 2), 30u);
    CHECK_EQ(ByteAt(Bytes, 11 + 3), 40u);   // 第二像素 R(无 A 字节)
    CHECK_EQ(ByteAt(Bytes, 11 + 9), 100u);  // 第 4 像素 R(行1 第 2 像素)
    CHECK_EQ(ByteAt(Bytes, 11 + 11), 120u); // 第 4 像素 B
}

TEST_CASE(PpmFloatQuantizesLinearToSrgb)
{
    // 1×1 RGBA32_Float: 量化与 infra::detail::linearToSrgbByteFast 同源。
    float const Channels[4] = { 0.0f, 0.5f, 1.0f, 0.0f };
    std::byte Pixel[16];
    std::memcpy(Pixel, Channels, sizeof(Channels));
    PpmImageSink Sink;
    REQUIRE(Sink.write(PpmPath, 1, 1, EPixelFormat::RGBA32_Float, Pixel));

    std::vector<unsigned char> const Bytes = ReadFileBytes(PpmPath);
    std::filesystem::remove(PpmPath);
    CHECK_EQ(Bytes.size(), size_t(11 + 3));
    CHECK_EQ(ByteAt(Bytes, 11 + 0), uint8_t(infra::detail::linearToSrgbByteFast(0.0f)));
    CHECK_EQ(ByteAt(Bytes, 11 + 1), uint8_t(infra::detail::linearToSrgbByteFast(0.5f)));
    CHECK_EQ(ByteAt(Bytes, 11 + 2), uint8_t(infra::detail::linearToSrgbByteFast(1.0f)));
}

TEST_CASE(PpmInsufficientPixelsRejectedWithoutFile)
{
    // 修复 H7: 需要 4×4=16 像素, 仅给 3 像素 —— 返回 false 且不创建文件
    // (校验前置, 不再静默截断成不完整图像)。
    std::byte const TooFew[12] = {};
    PpmImageSink Sink;
    CHECK(!Sink.write(PpmPath, 4, 4, EPixelFormat::RGBA8_UNorm, TooFew));
    CHECK(!std::filesystem::exists(PpmPath));

    // RGBA32_Float 同样按 16B/像素 校验。
    std::byte const FloatTooFew[16] = {};
    CHECK(!Sink.write(PpmPath, 2, 2, EPixelFormat::RGBA32_Float, FloatTooFew));
    CHECK(!std::filesystem::exists(PpmPath));
}

TEST_CASE(PpmUnwritablePathReturnsFalse)
{
    // 修复 H7: 目录作为输出路径 → fopen 失败, 返回 false(不抛异常)。
    std::error_code Ec;
    std::filesystem::create_directory(DirPath, Ec);
    REQUIRE(!Ec);   // 目录创建成功才能保证 fopen(目录) 必失败
    PpmImageSink Sink;
    std::byte const Pixels[4] = { std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4} };
    CHECK(!Sink.write(DirPath, 1, 1, EPixelFormat::RGBA8_UNorm, Pixels));
    std::filesystem::remove(DirPath);
}

// ============================================================================
// TGA
// ============================================================================

TEST_CASE(TgaHeaderAndBgraByteOrder)
{
    // 1×2 RGBA8 → 18 字节头 + 2×4 数据(BGRA 顺序)。
    std::byte const Pixels[] = {
        std::byte{10}, std::byte{20}, std::byte{30}, std::byte{255},   // (0,0)
        std::byte{40}, std::byte{50}, std::byte{60}, std::byte{128},   // (0,1)
    };
    TgaImageSink Sink;
    REQUIRE(Sink.write(TgaPath, 1, 2, EPixelFormat::RGBA8_UNorm, Pixels));

    std::vector<unsigned char> const Bytes = ReadFileBytes(TgaPath);
    std::filesystem::remove(TgaPath);
    CHECK_EQ(Bytes.size(), size_t(18 + 2 * 4));
    // 头: 长度 0 / 无调色板(类型 2 真彩)/ 宽高小端 1×2 / 位深 32 / 描述符 0x28
    CHECK_EQ(ByteAt(Bytes, 2), 2u);
    CHECK_EQ(ByteAt(Bytes, 12), 1u);    // 宽低字节
    CHECK_EQ(ByteAt(Bytes, 13), 0u);    // 宽高字节
    CHECK_EQ(ByteAt(Bytes, 14), 2u);    // 高低字节
    CHECK_EQ(ByteAt(Bytes, 15), 0u);
    CHECK_EQ(ByteAt(Bytes, 16), 32u);
    CHECK_EQ(ByteAt(Bytes, 17), 0x28u);
    // 数据: B G R A
    CHECK_EQ(ByteAt(Bytes, 18 + 0), 30u);
    CHECK_EQ(ByteAt(Bytes, 18 + 1), 20u);
    CHECK_EQ(ByteAt(Bytes, 18 + 2), 10u);
    CHECK_EQ(ByteAt(Bytes, 18 + 3), 255u);
    CHECK_EQ(ByteAt(Bytes, 18 + 4), 60u);   // 第二像素 B
    CHECK_EQ(ByteAt(Bytes, 18 + 7), 128u);  // 第二像素 A
}

TEST_CASE(TgaWidthOver65535Rejected)
{
    // TGA 头宽高 16 位: > 65535 报错拒绝(此前静默截断)。
    TgaImageSink Sink;
    std::byte const Pixels[4] = {};
    CHECK(!Sink.write(TgaPath, 65536, 1, EPixelFormat::RGBA8_UNorm, Pixels));
    CHECK(!Sink.write(TgaPath, 1, 65536, EPixelFormat::RGBA8_UNorm, Pixels));
    CHECK(!std::filesystem::exists(TgaPath));
    // 上限值合法(但像素数据不足, 由数据校验拒绝 —— 两条路径都覆盖)。
    std::vector<std::byte> Enough(size_t(65535) * 4, std::byte{0});
    CHECK(!Sink.write(TgaPath, 65535, 2, EPixelFormat::RGBA8_UNorm,
                      std::span<std::byte const>(Enough)));
    CHECK(!std::filesystem::exists(TgaPath));
}

TEST_CASE(TgaInsufficientPixelsRejected)
{
    TgaImageSink Sink;
    std::byte const TooFew[8] = {};   // 2×2 需要 16 字节
    CHECK(!Sink.write(TgaPath, 2, 2, EPixelFormat::RGBA8_UNorm, TooFew));
    CHECK(!std::filesystem::exists(TgaPath));
}
