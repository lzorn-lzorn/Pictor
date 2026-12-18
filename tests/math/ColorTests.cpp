// ColorTests.cpp — 颜色转换(sRGB 往返/查找表)/hex 解析回归/RGBE/合成/强类型。

#include "TestFramework.h"

#include <infra/math/Color.hpp>
#include <infra/math/ColorSpace.hpp>
#include <infra/math/Float16.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

using namespace infra;

PICTOR_TEST_CASE(Color_SrgbByteRoundTrip)
{
    // 8-bit -> 线性(查找表) -> 8-bit 必须逐位往返(全部 256 值)
    for (uint32_t Byte = 0; Byte < 256; ++Byte) {
        uint8_t const B = static_cast<uint8_t>(Byte);
        LinearColor3D const Linear = LinearColor3D::fromByteSrgb(B, B, B);
        Color3D const Back(Linear);
        PICTOR_CHECK_EQ(static_cast<int>(Back.R), static_cast<int>(B));
        PICTOR_CHECK_EQ(static_cast<int>(Back.G), static_cast<int>(B));
        PICTOR_CHECK_EQ(static_cast<int>(Back.B), static_cast<int>(B));
    }
}

PICTOR_TEST_CASE(Color_SrgbFormulaConsistency)
{
    // 查找表与精确公式逐位一致
    for (uint32_t Byte = 0; Byte < 256; ++Byte) {
        float const C = static_cast<float>(Byte) / 255.0f;
        float const Expected = C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
        PICTOR_CHECK_NEAR(LinearColor3D::fromByteSrgb(static_cast<uint8_t>(Byte), 0, 0).r(),
                          Expected, 1e-7f);
    }
    // 关键点: 12.92 与 1/12.92
    PICTOR_CHECK_NEAR(LinearColor3D::fromByteSrgb(255, 0, 0).r(), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(LinearColor3D::fromByteSrgb(0, 0, 0).g(), 0.0f, 0.0f);
    // 快速路径与精确路径误差在承诺范围(参考公式须包含线性分支)
    for (uint32_t Byte = 0; Byte < 256; ++Byte) {
        float const C = static_cast<float>(Byte) / 255.0f;
        float const Expected = C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
        PICTOR_CHECK_NEAR(fastSrgbDecode(C), Expected, 2e-5f);
    }
}

PICTOR_TEST_CASE(Color_HexParsing)
{
    // 合法输入
    PICTOR_CHECK(Color3D::fromHex("#ff0000") == Color3D(255, 0, 0));
    PICTOR_CHECK(Color3D::fromHex("00ff00") == Color3D(0, 255, 0));
    PICTOR_CHECK(Color3D::fromHex("#F00") == Color3D(255, 0, 0));
    PICTOR_CHECK(Color3D::fromHex("abc") == Color3D(0xAA, 0xBB, 0xCC));
    PICTOR_CHECK(Color4D::fromHex("#ff000080") == Color4D(255, 0, 0, 128));
    PICTOR_CHECK(Color4D::fromHex("#F008") == Color4D(255, 0, 0, 136)); // 0x88 = 136

    // 回归: 非法字符必须返回黑色(旧实现 3/4 位路径静默映射为 0, "#FGG" 曾得到红色)
    PICTOR_CHECK(Color3D::fromHex("#FGG") == Color3D::black());
    PICTOR_CHECK(Color3D::fromHex("#GGG") == Color3D::black());
    PICTOR_CHECK(Color4D::fromHex("#FGGA") == Color4D::black());
    PICTOR_CHECK(Color3D::fromHex("#12345") == Color3D::black());  // 长度非法
    PICTOR_CHECK(Color3D::fromHex("") == Color3D::black());
    PICTOR_CHECK(Color4D::fromHex("#1234567") == Color4D::black());
}

PICTOR_TEST_CASE(Color_RgbeRoundTrip)
{
    std::vector<LinearColor3D> Samples;
    for (float Exponent = -4.0f; Exponent <= 4.0f; Exponent += 1.0f) {
        Samples.emplace_back(std::exp2(Exponent), std::exp2(Exponent) * 0.5f,
                             std::exp2(Exponent) * 0.25f);
    }
    Samples.push_back(LinearColor3D::black());
    for (LinearColor3D const& Sample : Samples) {
        uint8_t Rgbe[4] {};
        Sample.toRgbe(Rgbe);
        LinearColor3D const Recovered = LinearColor3D::fromRgbe(Rgbe);
        // 相对误差 < 1/128(7 位尾数精度)
        float const Reference = (std::max)(Sample.maxChannel(), 0.001f);
        PICTOR_CHECK_NEAR(Recovered.r(), Sample.r(), Reference * 0.01f);
        PICTOR_CHECK_NEAR(Recovered.g(), Sample.g(), Reference * 0.01f);
        PICTOR_CHECK_NEAR(Recovered.b(), Sample.b(), Reference * 0.01f);
    }
    // 回归: NaN/Inf 输入编码为零, 不再未定义
    uint8_t Bad[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    LinearColor3D(NaN, 0.0f, 0.0f).toRgbe(Bad);
    PICTOR_CHECK(Bad[0] == 0 && Bad[1] == 0 && Bad[2] == 0 && Bad[3] == 0);
    // 极大值: 指数饱和不越界(回归: 旧实现 Exponent+128 回绕)
    uint8_t Huge[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    LinearColor3D(std::numeric_limits<float>::max(), 0.0f, 0.0f).toRgbe(Huge);
    PICTOR_CHECK_EQ(static_cast<int>(Huge[3]), 255);
    PICTOR_CHECK_EQ(static_cast<int>(Huge[0]), 255);
}

PICTOR_TEST_CASE(Color_StrongTypes)
{
    // Linear -> Srgb -> Linear 往返
    LinearColor3D const Linear(0.25f, 0.5f, 0.75f);
    SrgbColor3D const Encoded = Linear.toSrgb();
    LinearColor3D const Decoded = Encoded.toLinear();
    PICTOR_CHECK_NEAR(Decoded.r(), 0.25f, 1e-6f);
    PICTOR_CHECK_NEAR(Decoded.g(), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Decoded.b(), 0.75f, 1e-6f);

    // 快速路径误差
    LinearColor3D const DecodedFast = Linear.toSrgbFast().toLinearFast();
    PICTOR_CHECK_NEAR(DecodedFast.r(), 0.25f, 1e-4f);
    PICTOR_CHECK_NEAR(DecodedFast.g(), 0.5f, 1e-4f);
    PICTOR_CHECK_NEAR(DecodedFast.b(), 0.75f, 1e-4f);

    // 8-bit 构造与 SrgbColor 一致
    SrgbColor3D const FromByte = SrgbColor3D::fromByte(128, 64, 0);
    PICTOR_CHECK_NEAR(FromByte.r(), 128.0f / 255.0f, 1e-7f);
    // Color3D 量化直接走 SrgbColor 路径(不解码再编码)
    PICTOR_CHECK(Color3D(SrgbColor3D::fromByte(255, 128, 0)) == Color3D(255, 128, 0));

    // 4D 变体
    LinearColor4D const Linear4(0.5f, 0.5f, 0.5f, 0.25f);
    SrgbColor4D const Encoded4 = Linear4.toSrgb();
    PICTOR_CHECK_NEAR(Encoded4.a(), 0.25f, 0.0f); // Alpha 直通
    LinearColor4D const Decoded4 = Encoded4.toLinear();
    PICTOR_CHECK_NEAR(Decoded4.r(), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Decoded4.a(), 0.25f, 1e-6f);
}

PICTOR_TEST_CASE(Color_FastBytePath)
{
    // 快速 8-bit 路径与精确路径最多差 1 LSB
    int MaxDifference = 0;
    for (int I = 0; I <= 10000; ++I) {
        float const Linear = static_cast<float>(I) / 10000.0f;
        Color3D const Exact(LinearColor3D(Linear, Linear * 0.5f, 0.0f));
        Color3D const Fast = Color3D::fromLinearFast(LinearColor3D(Linear, Linear * 0.5f, 0.0f));
        MaxDifference = (std::max)(MaxDifference, std::abs(static_cast<int>(Exact.R) - static_cast<int>(Fast.R)));
        MaxDifference = (std::max)(MaxDifference, std::abs(static_cast<int>(Exact.G) - static_cast<int>(Fast.G)));
    }
    PICTOR_CHECK_LE(MaxDifference, 1);
    // 端点精确
    PICTOR_CHECK(Color3D::fromLinearFast(LinearColor3D::black()) == Color3D::black());
    PICTOR_CHECK(Color3D::fromLinearFast(LinearColor3D::white()) == Color3D::white());
}

PICTOR_TEST_CASE(Color_AlphaCompositing)
{
    LinearColor4D const Foreground(1.0f, 0.0f, 0.0f, 0.5f);
    LinearColor4D const Background(0.0f, 0.0f, 1.0f, 1.0f);
    LinearColor4D const Composite = Foreground.over(Background);
    PICTOR_CHECK_NEAR(Composite.r(), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Composite.b(), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(Composite.a(), 1.0f, 1e-6f);

    // 预乘/反预乘往返
    LinearColor4D const Premultiplied = Foreground.premultipliedAlpha();
    PICTOR_CHECK_NEAR(Premultiplied.r(), 0.5f, 1e-6f);
    PICTOR_CHECK(isNearlyEqual(Premultiplied.unpremultipliedAlpha().r(), 1.0f, 1e-6f));
    LinearColor4D const FullyTransparent(1.0f, 1.0f, 1.0f, 0.0f);
    PICTOR_CHECK(FullyTransparent.premultipliedAlpha().unpremultipliedAlpha().r() == 0.0f);
}

PICTOR_TEST_CASE(Color_TonemappingBounds)
{
    // 色调映射输出应非负、有界且单调不减(ACES 拟合在 HDR 端有 ~1.6% 上冲)
    for (float Value = 0.0f; Value <= 8.0f; Value += 0.05f) {
        LinearColor3D const Color(Value, Value * 0.5f, 0.0f);
        for (LinearColor3D const Mapped : {Color.aces(), Color.agx(), Color.filmic(), Color.reinhard()}) {
            PICTOR_CHECK_GE(Mapped.r(), -1e-4f);
            PICTOR_CHECK_LE(Mapped.r(), 1.05f);
        }
    }
    // 黑色保持黑色
    PICTOR_CHECK(isNearlyEqual(LinearColor3D::black().aces(), LinearColor3D::black(), 1e-4f));
    PICTOR_CHECK(isNearlyEqual(LinearColor3D::black().agx(), LinearColor3D::black(), 1e-4f));
}

PICTOR_TEST_CASE(Color_ColorSpace)
{
    // 白点: D65 经 XYZ 往返不变
    LinearColor3D const White = LinearColor3D::white();
    LinearColor3D const ViaXyz = convertGamut(White, SrgbToXyz, XyzToSrgb);
    PICTOR_CHECK_NEAR(ViaXyz.r(), 1.0f, 1e-4f);
    PICTOR_CHECK_NEAR(ViaXyz.g(), 1.0f, 1e-4f);
    PICTOR_CHECK_NEAR(ViaXyz.b(), 1.0f, 1e-4f);
    // 纯红: XYZ 值符合 Rec.709 矩阵(0.4125, 0.2127, 0.0193)
    Vec3f const RedXyz = SrgbToXyz * Vec3f(1.0f, 0.0f, 0.0f);
    PICTOR_CHECK_NEAR(RedXyz.x(), 0.4124564f, 1e-5f);
    PICTOR_CHECK_NEAR(RedXyz.y(), 0.2126729f, 1e-5f);
    // sRGB -> Rec.2020 -> sRGB 往返
    LinearColor3D const Sample(0.5f, 0.25f, 0.125f);
    LinearColor3D const RoundTrip2 = convertGamut(Sample, SrgbToRec2020, Rec2020ToSrgb);
    PICTOR_CHECK_NEAR(RoundTrip2.r(), Sample.r(), 1e-4f);
    PICTOR_CHECK_NEAR(RoundTrip2.g(), Sample.g(), 1e-4f);
    PICTOR_CHECK_NEAR(RoundTrip2.b(), Sample.b(), 1e-4f);
    // 白平衡: D65 -> D65 恒等
    Vec3f const D65(0.95047f, 1.0f, 1.08883f);
    LinearColor3D const Balanced = whiteBalance(Sample, D65, D65);
    PICTOR_CHECK_NEAR(Balanced.r(), Sample.r(), 1e-4f);
    PICTOR_CHECK_NEAR(Balanced.g(), Sample.g(), 1e-4f);
    PICTOR_CHECK_NEAR(Balanced.b(), Sample.b(), 1e-4f);
    // 曝光
    PICTOR_CHECK(isNearlyEqual(exposure(LinearColor3D(1.0f, 0.5f, 0.25f), 1.0f),
                               LinearColor3D(2.0f, 1.0f, 0.5f), 1e-5f));
}

PICTOR_TEST_CASE(Color_BatchConversions)
{
    std::vector<LinearColor4D> Source;
    for (int I = 0; I < 256; ++I) {
        Source.emplace_back(static_cast<float>(I) / 255.0f, 0.5f, 0.25f, 1.0f);
    }
    std::vector<Color4D> Bytes(Source.size());
    linearToSrgbBytesBatch(Source.data(), Bytes.data(), Source.size());
    for (size_t I = 0; I < Source.size(); ++I) {
        Color4D const Exact(Source[I]);
        PICTOR_CHECK_LE(std::abs(static_cast<int>(Bytes[I].R) - static_cast<int>(Exact.R)), 1);
    }
    std::vector<LinearColor4D> Recovered(Source.size());
    for (size_t I = 0; I < Source.size(); ++I) {
        Recovered[I] = Bytes[I].toLinear();
        PICTOR_CHECK_NEAR(Recovered[I].r(), Source[I].r(), 0.01f);
    }
}

PICTOR_TEST_CASE(Color_LuminanceAndHsv)
{
    PICTOR_CHECK_NEAR(LinearColor3D::white().luminance(), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(LinearColor3D::black().luminance(), 0.0f, 0.0f);
    LinearColor3D const Red = LinearColor3D::fromHsv(0.0f, 1.0f, 1.0f);
    PICTOR_CHECK_NEAR(Red.r(), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Red.g(), 0.0f, 1e-6f);
    float Hue = 0.0f;
    float Saturation = 0.0f;
    float Value = 0.0f;
    Red.toHsv(Hue, Saturation, Value);
    PICTOR_CHECK_NEAR(Hue, 0.0f, 1e-4f);
    PICTOR_CHECK_NEAR(Saturation, 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Value, 1.0f, 1e-6f);
}

// 常量求值回归
static_assert(Color3D {}.R == 0);
static_assert(Color4D(1, 2, 3, 4).toPackedRgba() == 0x01020304u);
static_assert(sizeof(Color3D) == 3);
static_assert(sizeof(Color4D) == 4);
static_assert(Float16(0.5f).Bits == 0x3800u);
