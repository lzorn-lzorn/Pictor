#pragma once

#include <algorithm>
#include <cmath>
#include <concepts>
#include <limits>
#include <numbers>

namespace infra
{

/**
 * @brief 数值概念: 约束类型为整型或浮点型
 * @tparam Number 待约束类型
 */
template <typename Number>
concept Arithmetic = std::integral<Number> || std::floating_point<Number>;

// 浮点容差常量
inline constexpr float Epsilon = std::numeric_limits<float>::epsilon();
inline constexpr float Tiny = 1.0e-5f;

inline constexpr float Pi = std::numbers::pi_v<float>;
inline constexpr float InversePi = std::numbers::inv_pi_v<float>;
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

} // namespace infra
