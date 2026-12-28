#pragma once
// ============================================================================
// Units.hpp — 引擎基础单位系统(header-only, C++23; 仿 UE FUnits 的编译期设计)
// ============================================================================
//
// [定位]
//   世界空间的单位体系: 维度(Dim) + 单位(Unit) + 带单位数值(Quantity)。
//   量纲分析全部在编译期完成: 米×米 = 平方米, kg×m/s² = 牛顿, rad/s ≠ Hz,
//   米+千克 = 编译错误。运行时零开销 —— 一切换算都是编译期乘除。
//
// [世界存量单位]
//   引擎内部(世界空间)的裸 float 一律使用 {厘米, 千克, 秒, 弧度}(UE 同款):
//     1 世界单位 = 1 cm; 重力 -980 cm/s²; 世界力单位 = cN(厘牛)。
//   带单位类型只允许出现在边界(资产导入 / 编辑器 UI / 物理引擎桥 / 常量
//   定义), 渲染与场景热路径保持裸 float(约定常量见 WorldUnits.hpp,
//   与物理引擎 SI 的换算只允许出现在 PhysicsBridge.hpp)。
//
// [与像素的关系]
//   本系统的单位是游戏世界的物理量, 与像素 / 物理像素 / dp 没有任何换算
//   关系; 世界 ↔ 屏幕的唯一通道是相机投影矩阵(每帧), 不存在
//   "1 米 = N 像素"这类常量(反模式, 禁止入库)。
//
// [维度全表]
//   基准: 长度 L / 质量 M / 时间 T / 角度 A。
//   派生: 速度 <1,0,-1,0>、加速度 <1,0,-2,0>、力 <1,1,-2,0>、
//   力矩/能量 <2,1,-2,0>(同维度, 靠单位标签区分)、功率 <2,1,-3,0>、
//   压强 <-1,1,-2,0>、密度 <-3,1,0,0>、动量/冲量 <1,1,-1,0>、
//   转动惯量 <2,1,0,0>、角速度 <0,0,-1,1>、频率 <0,0,-1,0>(rad/s ≠ Hz)。

#include <type_traits>

namespace infra::units {

// ── 维度: <L, M, T, A> 整数幂 ─────────────────────────────────────────────
template <int L, int M, int T, int A = 0>
struct Dim {
    static constexpr int l = L; // 长度幂
    static constexpr int m = M; // 质量幂
    static constexpr int t = T; // 时间幂
    static constexpr int a = A; // 角度幂(区分 rad/s 与 Hz)
};

using Length          = Dim<1, 0, 0>;
using Mass            = Dim<0, 1, 0>;
using Time            = Dim<0, 0, 1>;
using Angle           = Dim<0, 0, 0, 1>;
using Area            = Dim<2, 0, 0>;
using Volume          = Dim<3, 0, 0>;
using Velocity        = Dim<1, 0, -1>;
using Acceleration    = Dim<1, 0, -2>;
using AngularVelocity = Dim<0, 0, -1, 1>;
using Frequency       = Dim<0, 0, -1>; // Hz —— 与 rad/s 维度不同
using Force           = Dim<1, 1, -2>;
using Torque          = Dim<2, 1, -2>; // 与 Energy 同维度, 靠单位标签区分
using Energy          = Dim<2, 1, -2>;
using Power           = Dim<2, 1, -3>;
using Pressure        = Dim<-1, 1, -2>;
using Density         = Dim<-3, 1, 0>;
using Momentum        = Dim<1, 1, -1>; // 冲量同维度
using MomentOfInertia = Dim<2, 1, 0>;

// ── 单位 = 维度 + 相对 SI 基准单位(m / kg / s / rad)的分数 Num/Den ──────
// 注: clang(≥16)对浮点 NTTP 要求实参与形参类型精确一致(C++23 P1907R1),
//     因此 Num/Den 一律写作 long double 字面量(后缀 L), 整数形式会被拒。
template <typename DimT, long double NumV, long double DenV>
struct Unit {
    using Dim = DimT;
    static constexpr long double Num = NumV; // 1 个单位 = Num / Den 个 SI 基准单位
    static constexpr long double Den = DenV;
};

// 长度(SI 基准: m) —— 世界存量单位是 Centimeter(1 世界单位 = 1 cm)
using Meter         = Unit<Length, 1.0L, 1.0L>;
using Centimeter    = Unit<Length, 1.0L, 100.0L>;
using Millimeter    = Unit<Length, 1.0L, 1000.0L>;
using Kilometer     = Unit<Length, 1000.0L, 1.0L>;
using SquareMeter   = Unit<Area, 1.0L, 1.0L>;
using CubicMeter    = Unit<Volume, 1.0L, 1.0L>;
// 英制(资产导入/作者工具常用; 精确分数, 换算无累积误差; 以米为基准:
//  1 inch = 0.0254 m, 1 foot = 0.3048 m, 1 yard = 0.9144 m, 1 mile = 1609.344 m)
using Inch          = Unit<Length, 254.0L, 10'000.0L>;
using Foot          = Unit<Length, 3'048.0L, 10'000.0L>;
using Yard          = Unit<Length, 9'144.0L, 10'000.0L>;
using Mile          = Unit<Length, 1'609'344.0L, 1'000.0L>;

// 质量(SI: kg)/ 时间(SI: s)/ 角度(SI: rad) —— 世界存量与 SI 相同
using Kilogram     = Unit<Mass, 1.0L, 1.0L>;
using Gram         = Unit<Mass, 1.0L, 1000.0L>;
using Second       = Unit<Time, 1.0L, 1.0L>;
using Millisecond  = Unit<Time, 1.0L, 1000.0L>;
using Radian       = Unit<Angle, 1.0L, 1.0L>;
using Degree       = Unit<Angle, 3.14159265358979323846L, 180.0L>;

// 派生(SI 表达)
using MeterPerSec        = Unit<Velocity, 1.0L, 1.0L>;
using MeterPerSec2       = Unit<Acceleration, 1.0L, 1.0L>;
using Newton             = Unit<Force, 1.0L, 1.0L>;      // N = kg·m/s²
using NewtonMeter        = Unit<Torque, 1.0L, 1.0L>;
using Joule              = Unit<Energy, 1.0L, 1.0L>;
using Watt               = Unit<Power, 1.0L, 1.0L>;
using Pascal             = Unit<Pressure, 1.0L, 1.0L>;
using KgPerCubicMeter    = Unit<Density, 1.0L, 1.0L>;
using KgSquareMeter      = Unit<MomentOfInertia, 1.0L, 1.0L>;
using Hertz              = Unit<Frequency, 1.0L, 1.0L>;
using RadPerSec          = Unit<AngularVelocity, 1.0L, 1.0L>;
using NewtonSecond       = Unit<Momentum, 1.0L, 1.0L>;   // N·s = kg·m/s

// 派生(世界存量表达, 由 {cm, kg, s, rad} 一致推出; 与 SI 的换算见 PhysicsBridge.hpp)
using CentimeterPerSec      = Unit<Velocity, 1.0L, 100.0L>;         // cm/s
using CentimeterPerSec2     = Unit<Acceleration, 1.0L, 100.0L>;     // cm/s²
using Centinewton           = Unit<Force, 1.0L, 100.0L>;            // cN = kg·cm/s²
using CentinewtonCentimeter = Unit<Torque, 1.0L, 10'000.0L>;        // cN·cm = 1e-4 N·m(亦为世界能量单位)
using Hectopascal           = Unit<Pressure, 100.0L, 1.0L>;         // hPa = cN/cm² = 100 Pa
using KgPerCubicCm          = Unit<Density, 1'000'000.0L, 1.0L>;    // kg/cm³ = 1e6 kg/m³(水 = 0.001)
using KgSquareCm            = Unit<MomentOfInertia, 1.0L, 10'000.0L>; // kg·cm²
using CentinewtonSecond     = Unit<Momentum, 1.0L, 100.0L>;         // cN·s

// ── 编译期量纲运算 ────────────────────────────────────────────────────────
template <typename A, typename B>
using DimMul = Dim<A::l + B::l, A::m + B::m, A::t + B::t, A::a + B::a>;

template <typename A, typename B>
using DimDiv = Dim<A::l - B::l, A::m - B::m, A::t - B::t, A::a - B::a>;

// ── Quantity: 值按本标签的单位解释 ───────────────────────────────────────
template <typename UnitT, typename ValueT = float>
struct Quantity {
    ValueT Value{};

    constexpr explicit Quantity(ValueT V) noexcept : Value(V) {}

    /** @brief 取出裸数值 —— 与世界空间裸 float(cm) 交接的唯一出口。 */
    [[nodiscard]] constexpr ValueT operator()() const noexcept { return Value; }

    /** @brief 同维度显式换算; 跨维度是编译错误。 */
    template <typename ToUnit>
    [[nodiscard]] constexpr Quantity<ToUnit, ValueT> to() const noexcept {
        static_assert(std::is_same_v<typename UnitT::Dim, typename ToUnit::Dim>,
                      "units: 单位换算只能在同一维度内进行");
        return Quantity<ToUnit, ValueT>{static_cast<ValueT>(
            static_cast<long double>(Value) * ((UnitT::Num * ToUnit::Den) / (UnitT::Den * ToUnit::Num)))};
    }
};

// 加法/减法/比较: 仅同单位(跨单位先显式 to<>)
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator+(Quantity<U, V> A, Quantity<U, V> B) noexcept
{
    return Quantity<U, V>{A.Value + B.Value};
}
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator-(Quantity<U, V> A, Quantity<U, V> B) noexcept
{
    return Quantity<U, V>{A.Value - B.Value};
}
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator-(Quantity<U, V> A) noexcept
{
    return Quantity<U, V>{-A.Value};
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator==(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return A.Value == B.Value;
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator!=(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return !(A == B);
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator<(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return A.Value < B.Value;
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator<=(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return A.Value <= B.Value;
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator>(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return A.Value > B.Value;
}
template <typename U, typename V>
[[nodiscard]] constexpr bool operator>=(Quantity<U, V> const& A, Quantity<U, V> const& B) noexcept
{
    return A.Value >= B.Value;
}

// 乘法: 维度幂相加、尺度相乘 → 自动得到积单位(kg × m/s² = N, 编译器保证)
template <typename UA, typename UB, typename V>
[[nodiscard]] constexpr auto operator*(Quantity<UA, V> A, Quantity<UB, V> B) noexcept
{
    using P = Unit<DimMul<typename UA::Dim, typename UB::Dim>, UA::Num * UB::Num, UA::Den * UB::Den>;
    return Quantity<P, V>{A.Value * B.Value};
}
// 除法: 维度幂相减 → m / s = m/s
template <typename UA, typename UB, typename V>
[[nodiscard]] constexpr auto operator/(Quantity<UA, V> A, Quantity<UB, V> B) noexcept
{
    using P = Unit<DimDiv<typename UA::Dim, typename UB::Dim>, UA::Num * UB::Den, UA::Den * UB::Num>;
    return Quantity<P, V>{A.Value / B.Value};
}
// 标量乘除(无量纲缩放, 单位不变)
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator*(Quantity<U, V> A, V S) noexcept
{
    return Quantity<U, V>{A.Value * S};
}
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator*(V S, Quantity<U, V> A) noexcept
{
    return Quantity<U, V>{A.Value * S};
}
template <typename U, typename V>
[[nodiscard]] constexpr Quantity<U, V> operator/(Quantity<U, V> A, V S) noexcept
{
    return Quantity<U, V>{A.Value / S};
}

// ── 字面量(常用集; inline namespace: using namespace infra::units 即得) ──
inline namespace literals {

constexpr Quantity<Meter, double> operator""_m(unsigned long long V)
{
    return Quantity<Meter, double>{static_cast<double>(V)};
}
constexpr Quantity<Meter, double> operator""_m(long double V)
{
    return Quantity<Meter, double>{static_cast<double>(V)};
}
constexpr Quantity<Centimeter, double> operator""_cm(unsigned long long V)
{
    return Quantity<Centimeter, double>{static_cast<double>(V)};
}
constexpr Quantity<Centimeter, double> operator""_cm(long double V)
{
    return Quantity<Centimeter, double>{static_cast<double>(V)};
}
constexpr Quantity<Millimeter, double> operator""_mm(unsigned long long V)
{
    return Quantity<Millimeter, double>{static_cast<double>(V)};
}
constexpr Quantity<Millimeter, double> operator""_mm(long double V)
{
    return Quantity<Millimeter, double>{static_cast<double>(V)};
}
constexpr Quantity<Kilometer, double> operator""_km(unsigned long long V)
{
    return Quantity<Kilometer, double>{static_cast<double>(V)};
}
constexpr Quantity<Kilometer, double> operator""_km(long double V)
{
    return Quantity<Kilometer, double>{static_cast<double>(V)};
}
constexpr Quantity<Kilogram, double> operator""_kg(unsigned long long V)
{
    return Quantity<Kilogram, double>{static_cast<double>(V)};
}
constexpr Quantity<Kilogram, double> operator""_kg(long double V)
{
    return Quantity<Kilogram, double>{static_cast<double>(V)};
}
constexpr Quantity<Gram, double> operator""_g(unsigned long long V)
{
    return Quantity<Gram, double>{static_cast<double>(V)};
}
constexpr Quantity<Gram, double> operator""_g(long double V)
{
    return Quantity<Gram, double>{static_cast<double>(V)};
}
constexpr Quantity<Foot, double> operator""_ft(unsigned long long V)
{
    return Quantity<Foot, double>{static_cast<double>(V)};
}
constexpr Quantity<Foot, double> operator""_ft(long double V)
{
    return Quantity<Foot, double>{static_cast<double>(V)};
}
constexpr Quantity<Second, double> operator""_s(unsigned long long V)
{
    return Quantity<Second, double>{static_cast<double>(V)};
}
constexpr Quantity<Second, double> operator""_s(long double V)
{
    return Quantity<Second, double>{static_cast<double>(V)};
}
constexpr Quantity<Millisecond, double> operator""_ms(unsigned long long V)
{
    return Quantity<Millisecond, double>{static_cast<double>(V)};
}
constexpr Quantity<Millisecond, double> operator""_ms(long double V)
{
    return Quantity<Millisecond, double>{static_cast<double>(V)};
}
constexpr Quantity<Radian, double> operator""_rad(unsigned long long V)
{
    return Quantity<Radian, double>{static_cast<double>(V)};
}
constexpr Quantity<Radian, double> operator""_rad(long double V)
{
    return Quantity<Radian, double>{static_cast<double>(V)};
}
constexpr Quantity<Degree, double> operator""_deg(unsigned long long V)
{
    return Quantity<Degree, double>{static_cast<double>(V)};
}
constexpr Quantity<Degree, double> operator""_deg(long double V)
{
    return Quantity<Degree, double>{static_cast<double>(V)};
}

} // namespace literals

// ── 编译期自检(换算错在编译期暴露, 而不是渲染帧里) ──────────────────────
static_assert(Quantity<Meter, float>{2.5f}.to<Centimeter>().Value == 250.0f);
static_assert(Quantity<Foot, float>{3.0f}.to<Inch>().Value == 36.0f);
static_assert(Quantity<Newton, float>{10.0f}.to<Centinewton>().Value == 1000.0f);

using CheckForce = decltype(Quantity<Kilogram, float>{1.0f} * Quantity<MeterPerSec2, float>{9.8f});
static_assert(std::is_same_v<CheckForce, Quantity<Newton, float>>, "kg × m/s² 必须是牛顿");

using CheckSpeed = decltype(Quantity<Meter, float>{100.0f} / Quantity<Second, float>{9.58f});
static_assert(std::is_same_v<CheckSpeed, Quantity<MeterPerSec, float>>, "m / s 必须是 m/s");

using CheckArea = decltype(Quantity<Meter, float>{2.0f} * Quantity<Meter, float>{3.0f});
static_assert(std::is_same_v<CheckArea, Quantity<SquareMeter, float>>, "m × m 必须是 m²");

using CheckHertz = decltype(Quantity<Meter, float>{1.0f} / Quantity<Second, float>{1.0f});
static_assert(!std::is_same_v<CheckHertz, Quantity<Hertz, float>>, "m/s 与 Hz 维度不同(含长度幂)");

} // namespace infra::units
