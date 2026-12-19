// OfflineImageTests.cpp — PPM/TGA 图像输出测试(纯 CPU, 零 GPU 依赖)。
// ============================================================================
//
// 覆盖:
//   1. PPM 4x3 RGBA8: 头 "P6\n4 3\n255\n" + 数据字节数 + 首像素颜色;
//   2. TGA 2x2 RGBA8: 18 字节头字段(类型 2/宽高/位深 32/描述符 0x28)+ 数据;
//   3. RGBA32_Float 量化: 1.0 → 255, 0.0 → 0, 0.5 → [180,190];
//   4. R32_Float → PPM 灰度: 每像素三通道相等。
// 临时文件位于 std::filesystem::temp_directory_path(), 测试后删除。

#include "TestFramework.h"

#include <mirfak/offline/ImageSink.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace pictor::mirfak::offline;

namespace {

    /** @brief 生成唯一临时文件路径(进程内计数)。 */
    std::string UniqueTempPath(std::string_view Extension)
    {
        static std::atomic<uint64_t> Counter{0};
        std::filesystem::path const Path = std::filesystem::temp_directory_path()
            / ("pictor_mirfak_offline_" + std::to_string(++Counter) + std::string(Extension));
        return Path.string();
    }

    /** @brief 读取整个文件为字节向量(失败返回空)。 */
    std::vector<std::byte> ReadFile(std::string const& Path)
    {
        std::ifstream Input(Path, std::ios::binary);
        std::vector<std::byte> Data;
        if (Input) {
            Input.seekg(0, std::ios::end);
            std::streamoff const Size = Input.tellg();
            Input.seekg(0, std::ios::beg);
            if (Size > 0) {
                Data.resize(static_cast<size_t>(Size));
                Input.read(reinterpret_cast<char*>(Data.data()), Size);
            }
        }
        return Data;
    }

} // namespace

PICTOR_TEST_CASE(Offline_Ppm_Rgba8_HeaderAndPixels)
{
    std::string const Path = UniqueTempPath(".ppm");

    // 4x3 纯色 (200, 100, 50, 255)
    std::vector<std::byte> Pixels(4 * 3 * 4);
    for (size_t P = 0; P < 4 * 3; ++P) {
        Pixels[P * 4 + 0] = std::byte{200};
        Pixels[P * 4 + 1] = std::byte{100};
        Pixels[P * 4 + 2] = std::byte{50};
        Pixels[P * 4 + 3] = std::byte{255};
    }

    PpmImageSink Sink;
    Sink.write(Path, 4, 3, EPixelFormat::RGBA8_UNorm, Pixels);

    std::vector<std::byte> const Data = ReadFile(Path);
    std::filesystem::remove(Path);

    // 头 11 字节 + 4*3*3 像素数据
    PICTOR_CHECK_EQ(Data.size(), size_t(11 + 4 * 3 * 3));
    PICTOR_CHECK(Data.size() >= 11);
    std::string const Header(reinterpret_cast<char const*>(Data.data()), 11);
    PICTOR_CHECK_EQ(Header, std::string("P6\n4 3\n255\n"));

    // 首像素: RGBA8 → RGB(去 A)
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[11]), uint8_t(200));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[12]), uint8_t(100));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[13]), uint8_t(50));
}

PICTOR_TEST_CASE(Offline_Tga_Rgba8_HeaderAndData)
{
    std::string const Path = UniqueTempPath(".tga");

    // 2x2 RGBA (1,2,3,4)
    std::vector<std::byte> Pixels(2 * 2 * 4);
    for (size_t P = 0; P < 4; ++P) {
        Pixels[P * 4 + 0] = std::byte{1};
        Pixels[P * 4 + 1] = std::byte{2};
        Pixels[P * 4 + 2] = std::byte{3};
        Pixels[P * 4 + 3] = std::byte{4};
    }

    TgaImageSink Sink;
    Sink.write(Path, 2, 2, EPixelFormat::RGBA8_UNorm, Pixels);

    std::vector<std::byte> const Data = ReadFile(Path);
    std::filesystem::remove(Path);

    // 18 字节头 + 2*2*4 数据
    PICTOR_CHECK_EQ(Data.size(), size_t(18 + 16));
    PICTOR_CHECK(Data.size() >= 18 + 16);
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[0]), uint8_t(0));   // ID 长度
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[1]), uint8_t(0));   // 无颜色映射
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[2]), uint8_t(2));   // 未压缩真彩
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[12]), uint8_t(2));  // 宽(小端)= 2
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[13]), uint8_t(0));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[14]), uint8_t(2));  // 高(小端)= 2
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[15]), uint8_t(0));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[16]), uint8_t(32));  // 位深 32
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[17]), uint8_t(0x28)); // 自上而下 + alpha 8bit

    // 首像素: 输入 RGBA(1,2,3,4) → BGRA(3,2,1,4)
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[18]), uint8_t(3));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[19]), uint8_t(2));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[20]), uint8_t(1));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[21]), uint8_t(4));
}

PICTOR_TEST_CASE(Offline_Ppm_Rgba32Float_Quantization)
{
    std::string const Path = UniqueTempPath(".ppm");

    // 3x1: (1,1,1,1) (0,0,0,1) (0.5,0.5,0.5,1) —— 线性值
    std::array<float, 12> const Floats{
        1.0f, 1.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        0.5f, 0.5f, 0.5f, 1.0f,
    };
    std::vector<std::byte> Pixels(sizeof(Floats));
    std::memcpy(Pixels.data(), Floats.data(), sizeof(Floats));

    PpmImageSink Sink;
    Sink.write(Path, 3, 1, EPixelFormat::RGBA32_Float, Pixels);

    std::vector<std::byte> const Data = ReadFile(Path);
    std::filesystem::remove(Path);

    PICTOR_CHECK_EQ(Data.size(), size_t(11 + 9));
    PICTOR_CHECK(Data.size() >= 11 + 9);

    // 1.0 → 255
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[11]), uint8_t(255));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[12]), uint8_t(255));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[13]), uint8_t(255));
    // 0.0 → 0
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[14]), uint8_t(0));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[15]), uint8_t(0));
    PICTOR_CHECK_EQ(static_cast<uint8_t>(Data[16]), uint8_t(0));
    // 0.5 → sRGB 编码 ≈ 188(允许 ±8)
    for (size_t I = 17; I < 20; ++I) {
        uint8_t const Byte = static_cast<uint8_t>(Data[I]);
        PICTOR_CHECK(Byte >= 180 && Byte <= 190);
    }
}

PICTOR_TEST_CASE(Offline_Ppm_R32Float_Grayscale)
{
    std::string const Path = UniqueTempPath(".ppm");

    // 2x2: 0.0 / 0.25 / 0.5 / 1.0
    std::array<float, 4> const Floats{0.0f, 0.25f, 0.5f, 1.0f};
    std::vector<std::byte> Pixels(sizeof(Floats));
    std::memcpy(Pixels.data(), Floats.data(), sizeof(Floats));

    PpmImageSink Sink;
    Sink.write(Path, 2, 2, EPixelFormat::R32_Float, Pixels);

    std::vector<std::byte> const Data = ReadFile(Path);
    std::filesystem::remove(Path);

    PICTOR_CHECK_EQ(Data.size(), size_t(11 + 2 * 2 * 3));
    PICTOR_CHECK(Data.size() >= 11 + 12);

    // 灰度: 每像素三通道相等
    for (size_t P = 0; P < 4; ++P) {
        uint8_t const R = static_cast<uint8_t>(Data[11 + P * 3 + 0]);
        uint8_t const G = static_cast<uint8_t>(Data[11 + P * 3 + 1]);
        uint8_t const B = static_cast<uint8_t>(Data[11 + P * 3 + 2]);
        PICTOR_CHECK_EQ(R, G);
        PICTOR_CHECK_EQ(G, B);
    }
}

PICTOR_TEST_CASE(Offline_WriteFailure_ReportsWithoutThrowing)
{
    // 路径写失败(无法打开)→ stderr 报告并返回, 不抛异常
    std::vector<std::byte> Pixels(4, std::byte{0});
    PpmImageSink Ppm;
    PICTOR_CHECK_NO_THROW(Ppm.write("/definitely/not/a/writable/dir/out.ppm", 1, 1,
                                    EPixelFormat::RGBA8_UNorm, Pixels));
    TgaImageSink Tga;
    PICTOR_CHECK_NO_THROW(Tga.write("/definitely/not/a/writable/dir/out.tga", 1, 1,
                                    EPixelFormat::RGBA8_UNorm, Pixels));
}
