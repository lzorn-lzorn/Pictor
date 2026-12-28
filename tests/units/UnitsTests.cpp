// UnitsTests.cpp — 单位系统契约测试: 维度/换算/字面量/四则/世界存量常量.

#include <infra/math/units/Units.hpp>
#include <infra/math/units/WorldUnits.hpp>

#include "TestHarness.hpp"

#include <cmath>
#include <type_traits>

using namespace infra::units;

namespace {

constexpr double Pi = 3.14159265358979323846;

/** @brief 浮点近似比较(换算链含一次乘除, 不苛求精确相等)。 */
template <typename T>
bool Near(T A, T B, T Eps)
{
    return std::abs(A - B) < Eps;
}

} // namespace

TEST_CASE(LengthLiteralsConvertToWorldCentimeters)
{
    CHECK((2.5_m).to<Centimeter>().Value == 250.0);
    CHECK((1.0_km).to<Centimeter>().Value == 100'000.0);
    CHECK((250.0_cm).to<Meter>().Value == 2.5);
    CHECK((2.5_m).to<Centimeter>().to<Meter>().Value == 2.5); // 往返
}

TEST_CASE(ImperialUnitsConvertExactly)
{
    CHECK((3.0_ft).to<Inch>().Value == 36.0);
    CHECK((Quantity<Inch, double>{12.0}.to<Foot>().Value == 1.0));
    CHECK((Quantity<Yard, double>{1.0}.to<Foot>().Value == 3.0));
    CHECK((Quantity<Mile, double>{1.0}.to<Kilometer>().Value == 1.609344));
}

TEST_CASE(DegreeRadianConversions)
{
    CHECK(Near((180.0_deg).to<Radian>().Value, Pi, 1e-12));
    CHECK(Near((60.0_deg).to<Radian>().Value, 1.0471975511965977461542, 1e-12));
    CHECK((Near(Quantity<Radian, double>{Pi / 2.0}.to<Degree>().Value, 90.0, 1e-12)));
}

TEST_CASE(ForceIsMassTimesAcceleration)
{
    auto const F = Quantity<Kilogram, double>{5.0} * Quantity<MeterPerSec2, double>{2.0};
    static_assert(std::is_same_v<std::remove_cv_t<decltype(F)>, Quantity<Newton, double>>);
    CHECK(F.Value == 10.0);
    CHECK(F.to<Centinewton>().Value == 1000.0); // 世界存量力单位: cN

    auto const G = Quantity<Kilogram, double>{1.0} * Quantity<MeterPerSec2, double>{9.8};
    CHECK(Near(G.to<Centinewton>().Value, 980.0, 1e-9)); // 1 kg × 9.8 m/s² ≈ 980 cN
}

TEST_CASE(SpeedIsLengthOverTime)
{
    auto const V = Quantity<Meter, double>{100.0} / Quantity<Second, double>{9.58};
    static_assert(std::is_same_v<std::remove_cv_t<decltype(V)>, Quantity<MeterPerSec, double>>);
    CHECK(Near(V.Value, 10.438413361169102, 1e-12));
    CHECK(Near(V.to<CentimeterPerSec>().Value, 1043.8413361169102, 1e-9));
}

TEST_CASE(AreaAndVolumeByProduct)
{
    auto const A = 2.0_m * 3.0_m;
    static_assert(std::is_same_v<std::remove_cv_t<decltype(A)>, Quantity<SquareMeter, double>>);
    CHECK(A.Value == 6.0);

    auto const V = A * 4.0_m;
    static_assert(std::is_same_v<std::remove_cv_t<decltype(V)>, Quantity<CubicMeter, double>>);
    CHECK(V.Value == 24.0);
}

TEST_CASE(AngularVelocityDiffersFromFrequencyByDimension)
{
    // 量纲分析: rad / s 带角度幂, Hz 不带 —— 类型不同, 杜绝混用。
    auto const W = Quantity<Radian, double>{3.0} / Quantity<Second, double>{1.0};
    static_assert(std::is_same_v<std::remove_cv_t<decltype(W)>, Quantity<RadPerSec, double>>);
    static_assert(!std::is_same_v<std::remove_cv_t<decltype(W)>, Quantity<Hertz, double>>);
    CHECK(W.Value == 3.0);
}

TEST_CASE(SameUnitArithmeticAndComparison)
{
    CHECK(1.0_m + 2.0_m == 3.0_m);
    CHECK(3.0_m - 1.0_m == 2.0_m);
    CHECK((-1.0_m == Quantity<Meter, double>{-1.0}));
    CHECK(3.0_m * 2.0 == 6.0_m);
    CHECK(6.0_m / 2.0 == 3.0_m);
    CHECK((1.0_m < 2.0_m));
    CHECK((2.0_m >= 2.0_m));
    CHECK(1.0_m != 2.0_m);
}

TEST_CASE(WorldStorageConstants)
{
    CHECK(world::UnitsPerMeter == 100.0f);
    CHECK(world::UnitsPerCentimeter == 1.0f);
    CHECK(world::Gravity == -980.0f);
    CHECK(world::SpeedOfSound == 34'300.0f);
    CHECK(world::DefaultPlayerHeight == 180.0f);
    CHECK(world::DefaultCameraNear == 10.0f);
    CHECK(world::DefaultCameraFar == 100'000.0f);
    CHECK(world::DefaultLightRange == 10'000.0f);
    CHECK(world::DefaultShadowBias == 0.5f);
}

TEST_CASE(WorldConstantsAgreeWithTypedUnits)
{
    // 同一份事实的两种表达互证: 1 m = 100 cm, 重力 -9.8 m/s² = -980 cm/s²。
    CHECK((Quantity<Meter, double>{1.0}.to<Centimeter>().Value == world::UnitsPerMeter));
    CHECK((Near(Quantity<MeterPerSec2, double>{9.8}.to<CentimeterPerSec2>().Value,
                static_cast<double>(-world::Gravity), 1e-4)));
}
