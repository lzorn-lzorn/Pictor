// PhysicsBridgeTests.cpp — 物理引擎桥: 世界存量 {cm,kg,s,rad} ↔ SI 换算契约.
//
// 规则: 物理引擎(PhysX/Jolt/Bullet)一律 SI; 换算只允许出现在
// <infra/math/units/PhysicsBridge.hpp>。

#include <infra/math/units/PhysicsBridge.hpp>
#include <infra/math/units/WorldUnits.hpp>

#include "TestHarness.hpp"

#include <cmath>

using namespace infra::units;

namespace {

template <typename T>
bool Near(T A, T B, T Eps)
{
    return std::abs(A - B) < Eps;
}

} // namespace

TEST_CASE(BridgeScaleConstants)
{
    CHECK(physics::WorldToSiLength * 100.0L == 1.0L);
    CHECK(physics::WorldToSiVelocity * 100.0L == 1.0L);
    CHECK(physics::WorldToSiAccel * 100.0L == 1.0L);
    CHECK(physics::WorldToSiForce * 100.0L == 1.0L);
    CHECK(physics::WorldToSiTorque * 10'000.0L == 1.0L);
    CHECK(physics::WorldToSiEnergy * 10'000.0L == 1.0L);
    CHECK(physics::WorldToSiPower * 10'000.0L == 1.0L);
    CHECK(physics::WorldToSiPressure == 100.0L);
    CHECK(physics::WorldToSiDensity == 1'000'000.0L);
    CHECK(physics::WorldToSiInertia * 10'000.0L == 1.0L);
    CHECK(physics::WorldToSiImpulse * 100.0L == 1.0L);
}

TEST_CASE(TypedForceRoundTrip)
{
    Quantity<Centinewton, double> const WorldForce{980.0};
    auto const Si = physics::toSi(WorldForce);
    CHECK(Si.Value == 9.8); // cN → N
    CHECK(Near(physics::fromSi(Si).Value, 980.0, 1e-9)); // 往返
}

TEST_CASE(TypedTorqueEnergyRoundTrip)
{
    Quantity<CentinewtonCentimeter, double> const WorldTorque{10'000.0};
    CHECK(physics::toSi(WorldTorque).Value == 1.0);         // cN·cm → N·m
    CHECK(physics::toSiEnergy(WorldTorque).Value == 1.0);   // cN·cm → J
    CHECK(Near(physics::fromSi(physics::toSi(WorldTorque)).Value, 10'000.0, 1e-9));
}

TEST_CASE(TypedDensityPressureInertiaImpulse)
{
    // 水: 0.001 kg/cm³ = 1000 kg/m³
    CHECK((physics::toSi(Quantity<KgPerCubicCm, double>{0.001}).Value == 1000.0));
    CHECK((Near(physics::fromSi(Quantity<KgPerCubicMeter, double>{1000.0}).Value, 0.001, 1e-15)));

    CHECK((physics::toSi(Quantity<Hectopascal, double>{1.0}).Value == 100.0));      // hPa → Pa
    CHECK((physics::toSi(Quantity<KgSquareCm, double>{10'000.0}).Value == 1.0));    // kg·cm² → kg·m²
    CHECK((physics::toSi(Quantity<CentinewtonSecond, double>{100.0}).Value == 1.0)); // cN·s → N·s
}

TEST_CASE(TypedVelocityAcceleration)
{
    CHECK((physics::toSi(Quantity<CentimeterPerSec, double>{100.0}).Value == 1.0));
    CHECK((physics::toSi(Quantity<CentimeterPerSec2, double>{980.0}).Value == 9.8));
    CHECK((Near(physics::fromSi(Quantity<MeterPerSec2, double>{9.8}).Value, 980.0, 1e-9)));
}

TEST_CASE(GravityCrossCheck)
{
    // 世界常量与 SI 物理量的同源互证: 重力 -980 cm/s² = -9.8 m/s²。
    Quantity<CentimeterPerSec2, double> const WorldGravity{static_cast<double>(world::Gravity)};
    CHECK(Near(physics::toSi(WorldGravity).Value, -9.8, 1e-9));
}
