#pragma once

//
// MathCommon.hpp — 标量数学公共层: 常量 / 比较 / 插值 / 角度 / 位运算工具
//
// 浮点确定性契约(引擎级约定, 供回放 / 存档 / 物理等子系统参考):
//   - 基本运算(+ - * / sqrt fma)在 IEEE-754 下逐平台位级确定;
//   - 超越函数(sin/cos/exp/pow/atan2 等)由平台数学库提供, 不承诺跨平台位级一致,
//     只承诺 ULP 级一致(典型 1~2 ULP);
//   - 本模块一律不使用 -ffast-math 语义; FMA 收缩仅影响末位 ULP;
//   - 需要跨平台位级一致的场景(存档哈希 / 关键帧插值比较)请用整数或本模块
//     的哈希算法, 不要依赖浮点位模式。
//

#include <algorithm>
#include <bit>
#include <cmath>
#include <concepts>
#include <limits>
#include <numbers>
#include <type_traits>

namespace infra
{

/**
 * @brief 数值概念: 约束类型为整型或浮点型
 * @tparam Number 待约束类型
 */
template <typename Number>
concept Arithmetic = std::integral<Number> || std::floating_point<Number>;

// 浮点容差常量
inline constexpr float Epsilon = std::numeric_limits<float>::epsilon(); // 1.19e-7
inline constexpr float EpsilonSquared = Epsilon * Epsilon;
inline constexpr float Tiny = 1.0e-5f;

inline constexpr float Pi = std::numbers::pi_v<float>;
inline constexpr float TwoPi = std::numbers::pi_v<float> * 2.0f;
inline constexpr float HalfPi = std::numbers::pi_v<float> * 0.5f;
inline constexpr float InversePi = std::numbers::inv_pi_v<float>;
inline constexpr float InverseTwoPi = std::numbers::inv_pi_v<float> * 0.5f;
inline constexpr float SquareRootOfPi = 1.7724538509055160273f;
inline constexpr float InverseSquareRootOfPi = std::numbers::inv_sqrtpi_v<float>;
inline constexpr float SquareRootOfTwo = std::numbers::sqrt2_v<float>;
inline constexpr float InverseSquareRootOfTwo = 1.0f / SquareRootOfTwo;
inline constexpr float SquareRootOfThree = std::numbers::sqrt3_v<float>;
inline constexpr float InverseSquareRootOfThree = 1.0f / SquareRootOfThree;
inline constexpr float DegreesToRadians = Pi / 180.0f;
inline constexpr float RadiansToDegrees = 180.0f / Pi;

/**
 * @brief 指定数值类型的正无穷(整型实例化时返回 0, 无意义, 仅浮点类型有效)
 * @tparam NumType 数值类型
 */
template <typename NumType>
inline constexpr NumType Infinity = std::numeric_limits<NumType>::infinity();

inline constexpr float NaN = std::numeric_limits<float>::quiet_NaN();

// ===========================================================================
// 近似比较
// ===========================================================================

/**
 * @brief 判断两个浮点数在容差范围内是否近似相等
 * @tparam Number 浮点类型
 * @param Left 左操作数
 * @param Right 右操作数
 * @param Tolerance 容差; 默认 Tiny; 判据为 |Left-Right| <= Tolerance * max(|Left|, |Right|, 1)
 * @return 近似相等返回 true, 否则 false
 * @note 采用相对+绝对混合判据: 大数值按相对误差, 接近零的数值按绝对误差(Tolerance)。
 *       非有限策略: ±∞ / NaN 一律不近似相等 —— isNearlyZero(+∞) 为 false
 *       (否则 ∞-0=∞ 与 Tiny*∞=∞ 会让无穷误判为零, ∞-∞=NaN 的语义也不可预测).
 */
template <std::floating_point Number>
[[nodiscard]] constexpr bool isNearlyEqual(
    Number Left,
    Number Right,
    Number Tolerance = static_cast<Number>(Tiny)) noexcept
{
    if (!std::isfinite(Left) || !std::isfinite(Right)) {
        return false;
    }
    Number const Difference = std::abs(Left - Right);
    Number const Scale = std::max({std::abs(Left), std::abs(Right), Number{1}});
    return Difference <= Tolerance * Scale;
}

/**
 * @brief 判断一个浮点数是否近似为零
 * @tparam Number 浮点类型
 * @param Value 待判断值
 * @param Tolerance 容差; 默认 Tiny
 * @return 近似为零返回 true, 否则 false
 */
template <std::floating_point Number>
[[nodiscard]] constexpr bool isNearlyZero(
    Number Value,
    Number Tolerance = static_cast<Number>(Tiny)) noexcept
{
    return isNearlyEqual(Value, Number{}, Tolerance);
}

// ===========================================================================
// 插值与重映射
// ===========================================================================

/**
 * @brief 线性插值: (1-T)*A + T*B(实现与 std::lerp 一致, 但自实现以保证 constexpr)
 */
template <Arithmetic Number>
[[nodiscard]] constexpr Number lerp(Number A, Number B, Number T) noexcept
{
    if ((A <= 0 && B >= 0) || (A >= 0 && B <= 0)) {
        return T * B + (Number{1} - T) * A; // 防上溢形式
    }
    return A + T * (B - A);
}

/**
 * @brief 逆插值: T 使 lerp(A, B, T) == Value; A == B 时返回 0
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number invLerp(Number A, Number B, Number Value) noexcept
{
    if (A == B) {
        return Number{};
    }
    return (Value - A) / (B - A);
}

/**
 * @brief 值域重映射: Value 从 [InMin, InMax] 映射到 [OutMin, OutMax]
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number remap(
    Number Value,
    Number InMin,
    Number InMax,
    Number OutMin,
    Number OutMax) noexcept
{
    return lerp(OutMin, OutMax, invLerp(InMin, InMax, Value));
}

/**
 * @brief 钳位到 [0, 1]
 */
template <Arithmetic Number>
[[nodiscard]] constexpr Number saturate(Number Value) noexcept
{
    return std::clamp(Value, Number{}, Number{1});
}

/**
 * @brief 平滑阶跃(Hermite): 0 与 1 处一阶导为零; 输入未钳位, 由调用方保证范围
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number smoothstep(Number T) noexcept
{
    return T * T * (Number{3} - Number{2} * T);
}

/**
 * @brief 更平滑阶跃(五阶): 0 与 1 处一二阶导均为零
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number smootherstep(Number T) noexcept
{
    return T * T * T * (T * (T * Number{6} - Number{15}) + Number{10});
}

/**
 * @brief 符号函数: 负数 -1, 零 0, 正数 +1(浮点 NaN 返回 NaN)
 */
template <Arithmetic Number>
[[nodiscard]] constexpr Number sign(Number Value) noexcept
{
    return (Value > Number{}) - (Value < Number{});
}

// ===========================================================================
// 环绕与角度
// ===========================================================================

/**
 * @brief 将 Value 环绕到 [Low, High) 区间
 * @note High <= Low 时结果未定义
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number wrap(Number Value, Number Low, Number High) noexcept
{
    Number const Range = High - Low;
    Number Result = std::fmod(Value - Low, Range);
    if (Result < Number{}) {
        Result += Range;
    }
    return Result + Low;
}

/**
 * @brief 将弧度角环绕到 [-π, π]
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number wrapAngle(Number Radians) noexcept
{
    return wrap(Radians, -static_cast<Number>(Pi), static_cast<Number>(Pi));
}

/**
 * @brief 从 From 到 To 的最短角差(弧度, [-π, π])
 */
template <std::floating_point Number>
[[nodiscard]] constexpr Number angleDiff(Number From, Number To) noexcept
{
    return wrapAngle(To - From);
}

/**
 * @brief 角度制转弧度制
 */
template <Arithmetic Number>
[[nodiscard]] constexpr Number degreesToRadians(Number Degrees) noexcept
{
    if constexpr (std::integral<Number>) {
        return static_cast<double>(Degrees) * std::numbers::pi / 180.0;
    }
    else {
        return Degrees * static_cast<Number>(DegreesToRadians);
    }
}

/**
 * @brief 弧度制转角度制
 */
template <Arithmetic Number>
[[nodiscard]] constexpr Number radiansToDegrees(Number Radians) noexcept
{
    if constexpr (std::integral<Number>) {
        return static_cast<double>(Radians) * 180.0 / std::numbers::pi;
    }
    else {
        return Radians * static_cast<Number>(RadiansToDegrees);
    }
}

// ===========================================================================
// 2 的幂与对数位运算工具
// ===========================================================================

/**
 * @brief 是否为 2 的幂(0 返回 false)
 */
template <std::unsigned_integral Number>
[[nodiscard]] constexpr bool isPowerOfTwo(Number Value) noexcept
{
    return Value != 0 && (Value & (Value - 1)) == 0;
}

/**
 * @brief 不小于 Value 的最小 2 的幂(0 返回 1; 溢出时回绕, 与 std::bit_ceil 一致)
 */
template <std::unsigned_integral Number>
[[nodiscard]] constexpr Number nextPowerOfTwo(Number Value) noexcept
{
    return std::bit_ceil(Value);
}

/**
 * @brief 向下取整的以 2 为底对数(0 返回 0); 即最高置位的位置
 */
template <std::unsigned_integral Number>
[[nodiscard]] constexpr Number floorLog2(Number Value) noexcept
{
    if (Value == 0) {
        return Number{};
    }
    return static_cast<Number>(std::bit_width(Value) - 1);
}

} // namespace infra
