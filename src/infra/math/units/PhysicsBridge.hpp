#pragma once
// ============================================================================
// PhysicsBridge.hpp — 引擎 ↔ 物理引擎单位桥(世界 {cm,kg,s,rad} ↔ SI {m,kg,s,N…})
// ============================================================================
//
// [规则]
//   物理引擎(PhysX / Jolt / Bullet)一律使用 SI: 米、千克、秒、牛顿、N·m、
//   焦耳、瓦特、帕斯卡、kg/m³、kg·m²。世界存量 {cm, kg, s, rad} 与 SI 的
//   换算只允许出现在本文件 —— 其他任何地方禁止手写 ×100 之类的魔法常数。
//
// [换算表(世界 → SI)]
//   长度 cm → m                  ÷100
//   速度 cm/s、加速度 cm/s²     ÷100
//   力 cN = kg·cm/s²            ÷100      → N
//   力矩/能量 cN·cm             ÷10000    → N·m / J
//   功率 kg·cm²/s³              ÷10000    → W
//   压强 hPa                     ×100     → Pa
//   密度 kg/cm³                  ×1e6     → kg/m³
//   转动惯量 kg·cm²             ÷10000    → kg·m²
//   冲量 cN·s                    ÷100     → N·s
//   质量 / 时间 / 角度 / 频率   ×1
//
// [用法]
//   裸 float 快速路径(物理 SDK 调用点):
//     body->setLinearVelocity(V * physics::WorldToSiVelocity);
//   类型化路径(维度由编译器核对):
//     body->addForce(physics::toSi(Quantity<Centinewton>{980.0f}).Value);

#include <infra/math/units/Units.hpp>

namespace infra::units::physics {

// ── 裸 float 快速路径: 世界存量值 × 本组常量 = SI 值 ────────────────────
inline constexpr long double WorldToSiLength   = 1.0L / 100.0L;      // cm → m
inline constexpr long double WorldToSiVelocity = 1.0L / 100.0L;      // cm/s → m/s
inline constexpr long double WorldToSiAccel    = 1.0L / 100.0L;      // cm/s² → m/s²
inline constexpr long double WorldToSiForce    = 1.0L / 100.0L;      // cN → N
inline constexpr long double WorldToSiTorque   = 1.0L / 10'000.0L;   // cN·cm → N·m
inline constexpr long double WorldToSiEnergy   = 1.0L / 10'000.0L;   // cN·cm → J
inline constexpr long double WorldToSiPower    = 1.0L / 10'000.0L;   // kg·cm²/s³ → W
inline constexpr long double WorldToSiPressure = 100.0L;             // hPa → Pa
inline constexpr long double WorldToSiDensity  = 1'000'000.0L;       // kg/cm³ → kg/m³
inline constexpr long double WorldToSiInertia  = 1.0L / 10'000.0L;   // kg·cm² → kg·m²
inline constexpr long double WorldToSiImpulse  = 1.0L / 100.0L;      // cN·s → N·s

// ── 类型化路径: 世界存量 → SI(维度由编译器核对) ─────────────────────────
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Newton, ValueT> toSi(Quantity<Centinewton, ValueT> const& Q) noexcept
{
    return Q.template to<Newton>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<NewtonMeter, ValueT>
toSi(Quantity<CentinewtonCentimeter, ValueT> const& Q) noexcept
{
    return Q.template to<NewtonMeter>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Joule, ValueT> toSiEnergy(Quantity<CentinewtonCentimeter, ValueT> const& Q) noexcept
{
    return Q.template to<Joule>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Pascal, ValueT> toSi(Quantity<Hectopascal, ValueT> const& Q) noexcept
{
    return Q.template to<Pascal>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<KgPerCubicMeter, ValueT>
toSi(Quantity<KgPerCubicCm, ValueT> const& Q) noexcept
{
    return Q.template to<KgPerCubicMeter>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<MeterPerSec, ValueT>
toSi(Quantity<CentimeterPerSec, ValueT> const& Q) noexcept
{
    return Q.template to<MeterPerSec>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<MeterPerSec2, ValueT>
toSi(Quantity<CentimeterPerSec2, ValueT> const& Q) noexcept
{
    return Q.template to<MeterPerSec2>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<KgSquareMeter, ValueT>
toSi(Quantity<KgSquareCm, ValueT> const& Q) noexcept
{
    return Q.template to<KgSquareMeter>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<NewtonSecond, ValueT>
toSi(Quantity<CentinewtonSecond, ValueT> const& Q) noexcept
{
    return Q.template to<NewtonSecond>();
}

// ── 类型化路径: SI → 世界存量 ────────────────────────────────────────────
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Centimeter, ValueT> fromSi(Quantity<Meter, ValueT> const& Q) noexcept
{
    return Q.template to<Centimeter>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Centinewton, ValueT> fromSi(Quantity<Newton, ValueT> const& Q) noexcept
{
    return Q.template to<Centinewton>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<CentinewtonCentimeter, ValueT>
fromSi(Quantity<NewtonMeter, ValueT> const& Q) noexcept
{
    return Q.template to<CentinewtonCentimeter>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<Hectopascal, ValueT> fromSi(Quantity<Pascal, ValueT> const& Q) noexcept
{
    return Q.template to<Hectopascal>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<KgPerCubicCm, ValueT>
fromSi(Quantity<KgPerCubicMeter, ValueT> const& Q) noexcept
{
    return Q.template to<KgPerCubicCm>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<CentimeterPerSec, ValueT>
fromSi(Quantity<MeterPerSec, ValueT> const& Q) noexcept
{
    return Q.template to<CentimeterPerSec>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<CentimeterPerSec2, ValueT>
fromSi(Quantity<MeterPerSec2, ValueT> const& Q) noexcept
{
    return Q.template to<CentimeterPerSec2>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<KgSquareCm, ValueT>
fromSi(Quantity<KgSquareMeter, ValueT> const& Q) noexcept
{
    return Q.template to<KgSquareCm>();
}
template <typename ValueT>
[[nodiscard]] constexpr Quantity<CentinewtonSecond, ValueT>
fromSi(Quantity<NewtonSecond, ValueT> const& Q) noexcept
{
    return Q.template to<CentinewtonSecond>();
}

// ── 编译期自检(换算表与类型化路径互证) ───────────────────────────────────
static_assert(WorldToSiLength * 100.0L == 1.0L);
static_assert(WorldToSiTorque * 10'000.0L == 1.0L);
static_assert(WorldToSiDensity == 1'000'000.0L);
static_assert(toSi(Quantity<Centinewton, float>{10.0f}).Value == 0.1f);
static_assert(fromSi(Quantity<Newton, float>{0.1f}).Value == 10.0f);

} // namespace infra::units::physics
