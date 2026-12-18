// MathCommonTests.cpp — 标量工具 / 快速近似函数 / 半精度浮点 / SIMD 基元测试。
//
// 快速近似函数的误差上界在 MathFast.hpp 头注释中承诺; 本套件在稠密采样点上
// 与标准库对照, 若系数被误改将立即失败(同时充当系数的回归锁)。

#include "TestFramework.h"

#include <infra/math/Float16.hpp>
#include <infra/math/MathCommon.hpp>
#include <infra/math/MathFast.hpp>
#include <infra/math/Simd.hpp>
#include <infra/math/Vector.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

using namespace infra;

namespace
{
    constexpr float TestPi = Pi;
}

// ===========================================================================
// MathCommon
// ===========================================================================

PICTOR_TEST_CASE(MathCommon_NearlyEqual)
{
    PICTOR_CHECK(isNearlyEqual(1.0f, 1.0f + 1e-7f));
    PICTOR_CHECK(!isNearlyEqual(1.0f, 1.0f + 1e-3f));
    PICTOR_CHECK(isNearlyZero(1e-8f));
    PICTOR_CHECK(isNearlyZero(0.0f));
    PICTOR_CHECK(!isNearlyZero(1e-2f));
    // 非有限策略
    PICTOR_CHECK(!isNearlyEqual(Infinity<float>, Infinity<float>));
    PICTOR_CHECK(!isNearlyEqual(NaN, NaN));
    PICTOR_CHECK(!isNearlyZero(Infinity<float>));
    // 大数值按相对误差
    PICTOR_CHECK(isNearlyEqual(1e6f, 1e6f + 5.0f, Tiny));
}

PICTOR_TEST_CASE(MathCommon_LerpSmoothstep)
{
    PICTOR_CHECK_NEAR(lerp(2.0f, 4.0f, 0.25f), 2.5f, 1e-6f);
    PICTOR_CHECK_NEAR(invLerp(2.0f, 4.0f, 3.0f), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(remap(0.5f, 0.0f, 1.0f, 10.0f, 20.0f), 15.0f, 1e-6f);
    PICTOR_CHECK_NEAR(smoothstep(0.5f), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(smoothstep(0.0f), 0.0f, 1e-6f);
    PICTOR_CHECK_NEAR(smoothstep(1.0f), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(saturate(1.5f), 1.0f, 0.0f);
    PICTOR_CHECK_NEAR(saturate(-0.5f), 0.0f, 0.0f);
    PICTOR_CHECK_EQ(sign(-3), -1);
    PICTOR_CHECK_EQ(sign(0), 0);
    PICTOR_CHECK_EQ(sign(7), 1);
}

PICTOR_TEST_CASE(MathCommon_WrapAndAngle)
{
    PICTOR_CHECK_NEAR(wrap(3.5f, 0.0f, 1.0f), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(wrap(-0.5f, 0.0f, 1.0f), 0.5f, 1e-6f);
    PICTOR_CHECK_NEAR(wrapAngle(TestPi + 0.1f), -TestPi + 0.1f, 1e-5f);
    PICTOR_CHECK_NEAR(wrapAngle(-TestPi - 0.1f), TestPi - 0.1f, 1e-5f);
    PICTOR_CHECK_NEAR(angleDiff(TestPi * 0.9f, -TestPi * 0.9f), TestPi * 0.2f, 1e-5f);
    PICTOR_CHECK_NEAR(degreesToRadians(180.0f), TestPi, 1e-6f);
    PICTOR_CHECK_NEAR(radiansToDegrees(TestPi), 180.0f, 1e-4f);
}

PICTOR_TEST_CASE(MathCommon_PowerOfTwoTools)
{
    PICTOR_CHECK(isPowerOfTwo(1u));
    PICTOR_CHECK(isPowerOfTwo(1024u));
    PICTOR_CHECK(!isPowerOfTwo(0u));
    PICTOR_CHECK(!isPowerOfTwo(1000u));
    PICTOR_CHECK_EQ(nextPowerOfTwo(1u), 1u);
    PICTOR_CHECK_EQ(nextPowerOfTwo(5u), 8u);
    PICTOR_CHECK_EQ(nextPowerOfTwo(1000u), 1024u);
    PICTOR_CHECK_EQ(floorLog2(1u), 0u);
    PICTOR_CHECK_EQ(floorLog2(1024u), 10u);
    PICTOR_CHECK_EQ(floorLog2(0u), 0u);
}

// ===========================================================================
// MathFast — 误差上界回归锁
// ===========================================================================

PICTOR_TEST_CASE(MathFast_SinCosErrorBound)
{
    float MaxError = 0.0f;
    for (int I = 0; I <= 40000; ++I) {
        float const X = -TestPi + 2.0f * TestPi * static_cast<float>(I) / 40000.0f;
        MaxError = (std::max)(MaxError, std::abs(fastSin(X) - std::sin(X)));
        MaxError = (std::max)(MaxError, std::abs(fastCos(X) - std::cos(X)));
    }
    PICTOR_CHECK_LT(MaxError, 3.0e-7f);
    // 关键点
    PICTOR_CHECK_NEAR(fastSin(0.0f), 0.0f, 1e-7f);
    PICTOR_CHECK_NEAR(fastSin(HalfPi), 1.0f, 1e-7f);
    PICTOR_CHECK_NEAR(fastSin(-HalfPi), -1.0f, 1e-7f);
    PICTOR_CHECK_NEAR(fastCos(0.0f), 1.0f, 1e-7f);
    PICTOR_CHECK_NEAR(fastCos(TestPi), -1.0f, 1e-7f);
}

PICTOR_TEST_CASE(MathFast_Exp2ErrorBound)
{
    float MaxRelativeError = 0.0f;
    for (int I = 0; I <= 40000; ++I) {
        float const X = -20.0f + 40.0f * static_cast<float>(I) / 40000.0f;
        float const Reference = std::exp2(X);
        MaxRelativeError = (std::max)(MaxRelativeError, std::abs(fastExp2(X) - Reference) / Reference);
    }
    PICTOR_CHECK_LT(MaxRelativeError, 3.0e-7f);
    PICTOR_CHECK_NEAR(fastExp2(0.0f), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR(fastExp2(10.0f), 1024.0f, 1e-3f);
    PICTOR_CHECK_NEAR(fastExp2(-10.0f), 1.0f / 1024.0f, 1e-6f);
    PICTOR_CHECK_NEAR(fastExp2(-200.0f), std::exp2(-126.0f), 1e-30f); // 钳位到最小正规数
    PICTOR_CHECK_EQ(fastExp2(200.0f), Infinity<float>); // 钳位上溢
}

PICTOR_TEST_CASE(MathFast_Log2ErrorBound)
{
    float MaxAbsoluteError = 0.0f;
    for (int I = 0; I <= 40000; ++I) {
        float const X = std::exp2(-20.0f + 40.0f * static_cast<float>(I) / 40000.0f);
        MaxAbsoluteError = (std::max)(MaxAbsoluteError, std::abs(fastLog2(X) - std::log2(X)));
    }
    PICTOR_CHECK_LT(MaxAbsoluteError, 1.0e-5f);
    PICTOR_CHECK_NEAR(fastLog2(1.0f), 0.0f, 1e-5f);
    PICTOR_CHECK_NEAR(fastLog2(2.0f), 1.0f, 1e-5f);
    PICTOR_CHECK_NEAR(fastLog2(1024.0f), 10.0f, 1e-4f);
    PICTOR_CHECK(PictorTest::describe(fastLog2(0.0f)).find("nan") != std::string::npos); // 非正 → NaN
}

PICTOR_TEST_CASE(MathFast_SrgbEncodeDecodeErrorBound)
{
    float MaxEncodeError = 0.0f;
    float MaxDecodeError = 0.0f;
    for (int I = 0; I <= 40000; ++I) {
        float const C = static_cast<float>(I) / 40000.0f;
        float const ReferenceEncode =
            C <= 0.0031308f ? 12.92f * C : 1.055f * std::pow(C, 1.0f / 2.4f) - 0.055f;
        float const ReferenceDecode =
            C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
        MaxEncodeError = (std::max)(MaxEncodeError, std::abs(fastSrgbEncode(C) - ReferenceEncode));
        MaxDecodeError = (std::max)(MaxDecodeError, std::abs(fastSrgbDecode(C) - ReferenceDecode));
    }
    PICTOR_CHECK_LT(MaxEncodeError, 2.0e-5f);
    PICTOR_CHECK_LT(MaxDecodeError, 2.0e-5f);
    PICTOR_CHECK_NEAR(fastSrgbDecode(fastSrgbEncode(0.5f)), 0.5f, 1e-4f);
    PICTOR_CHECK_NEAR(fastSrgbEncode(1.0f), 1.0f, 1e-5f);
    PICTOR_CHECK_NEAR(fastSrgbDecode(1.0f), 1.0f, 1e-5f);
}

PICTOR_TEST_CASE(MathFast_InverseSqrtErrorBound)
{
    float MaxRelativeError = 0.0f;
    for (int I = 0; I <= 40000; ++I) {
        float const X = std::exp2(-20.0f + 40.0f * static_cast<float>(I) / 40000.0f);
        float const Reference = 1.0f / std::sqrt(X);
        MaxRelativeError = (std::max)(MaxRelativeError, std::abs(fastInverseSqrt(X) - Reference) / Reference);
    }
    PICTOR_CHECK_LT(MaxRelativeError, 5.0e-4f);
    PICTOR_CHECK_NEAR(fastSqrt(4.0f), 2.0f, 1e-3f);
}

// ===========================================================================
// Float16 — 全 65536 位模式 float 往返恒等
// ===========================================================================

PICTOR_TEST_CASE(Float16_ExhaustiveRoundTrip)
{
    // 非 NaN 位模式必须逐位往返; NaN 负载按规范化语义(保持 NaN 即可)
    int Mismatches = 0;
    for (uint32_t Bits = 0; Bits < 0x10000u; ++Bits) {
        uint16_t const HalfBits = static_cast<uint16_t>(Bits);
        bool const IsNaN = (HalfBits & 0x7C00u) == 0x7C00u && (HalfBits & 0x3FFu) != 0;
        Float16 const Half(HalfBits);
        float const AsFloat = static_cast<float>(Half);
        Float16 const Back(AsFloat);
        if (IsNaN) {
            if (!Back.isNaN()) {
                ++Mismatches;
            }
        }
        else if (Back.Bits != HalfBits) {
            ++Mismatches;
        }
    }
    PICTOR_CHECK_EQ(Mismatches, 0);
}

PICTOR_TEST_CASE(Float16_KnownValues)
{
    PICTOR_CHECK_NEAR(static_cast<float>(Float16(1.0f)), 1.0f, 0.0f);
    PICTOR_CHECK_NEAR(static_cast<float>(Float16(0.5f)), 0.5f, 0.0f);
    PICTOR_CHECK_NEAR(static_cast<float>(Float16(-2.0f)), -2.0f, 0.0f);
    PICTOR_CHECK_EQ(static_cast<float>(Float16(0.0f)), 0.0f);
    // -0 保留符号位
    PICTOR_CHECK_EQ(Float16(-0.0f).Bits, 0x8000u);
    // 最大/最小正规与次正规
    PICTOR_CHECK_NEAR(static_cast<float>(Float16(65504.0f)), 65504.0f, 0.0f);
    // 次正规范围 [2^-24, 2^-14) = [5.96e-8, 6.10e-5): 1e-7 可表示(量化步长 2^-24)
    PICTOR_CHECK_NEAR(static_cast<float>(Float16(1.0e-7f)), 1.0e-7f, 3.0e-8f);
    // 低于 2^-24 舍入为零
    PICTOR_CHECK_EQ(Float16(1.0e-8f).Bits, 0x0000u);
    PICTOR_CHECK(Float16(70000.0f).isInfinity());
    PICTOR_CHECK(Float16(NaN).isNaN());
    PICTOR_CHECK(Float16(Infinity<float>).isInfinity());
    PICTOR_CHECK(!Float16(NaN).isFinite());
    // RNE: 1.0 + 2^-11 恰好位于 1.0 与 1.0+2^-10 之间, 应舍入到偶数尾数(1.0)
    PICTOR_CHECK_EQ(Float16(1.0f + std::exp2(-11.0f)).Bits, Float16(1.0f).Bits);
    // 1.0 + 3·2^-11 恰位于 1+2^-10 与 1+2·2^-10 之间, 舍入到偶数尾数(0x3C02)
    PICTOR_CHECK_EQ(Float16(1.0f + 3.0f * std::exp2(-11.0f)).Bits,
                    static_cast<uint16_t>(0x3C02u));
}

// ===========================================================================
// Simd — 与标量语义一致性
// ===========================================================================

PICTOR_TEST_CASE(Simd_BasicConsistency)
{
    simd::SimdF4 const A(1.0f, 2.0f, 3.0f, 4.0f);
    simd::SimdF4 const B(5.0f, 6.0f, 7.0f, 8.0f);

    simd::SimdF4 const Sum = A + B;
    PICTOR_CHECK_NEAR(Sum.x(), 6.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Sum.w(), 12.0f, 1e-6f);

    simd::SimdF4 const Product = A * B;
    PICTOR_CHECK_NEAR(Product.y(), 12.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Product.z(), 21.0f, 1e-6f);

    PICTOR_CHECK_NEAR(dot(A, B), 1.0f * 5.0f + 2.0f * 6.0f + 3.0f * 7.0f + 4.0f * 8.0f, 1e-5f);

    simd::SimdF4 const Max = max(A, B);
    PICTOR_CHECK_NEAR(Max.x(), 5.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Max.w(), 8.0f, 1e-6f);

    simd::SimdF4 const SqrtValue = sqrt(A);
    PICTOR_CHECK_NEAR(SqrtValue.z(), std::sqrt(3.0f), 1e-3f);

    float Buffer[4] {};
    Sum.store(Buffer);
    PICTOR_CHECK_NEAR(Buffer[3], 12.0f, 1e-6f);
    PICTOR_CHECK_GT(::PictorTest::describe(simd::Name).size(), 0u);
}

// 常量求值回归: 数学核心类型必须在编译期可用
static_assert(lerp(0.0f, 1.0f, 0.5f) == 0.5f);
static_assert(Vector<float, 2>(1.0f, 2.0f).lengthSquared() == 5.0f);
static_assert(Float16(0.5f).Bits == 0x3800u);
static_assert(halfBitsToFloat(0x3C00u) == 1.0f);
static_assert(nextPowerOfTwo(9u) == 16u);
static_assert(isPowerOfTwo(256u));
static_assert(floorLog2(128u) == 7u);
// (isNearlyEqual 依赖 std::abs/isfinite, 部分标准库实现不支持常量求值;
//  其 constexpr 声明保留, 运行时行为见 MathCommon_NearlyEqual 与
//  MathCommon_WrapAndAngle 用例)
