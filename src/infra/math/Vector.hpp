#pragma once

#include "MathCommon.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>

namespace pictor::infra
{

template <Arithmetic Ty, size_t Dimensions>
struct Vector;

/**
 * @brief Vector 的类型特征提取
 * @tparam VectorType 向量类型
 */
template <typename VectorType>
struct VectorTraits;

template <Arithmetic Ty, size_t Dimensions>
struct VectorTraits<Vector<Ty, Dimensions>>
{
    using value_type = Ty;
    static constexpr size_t dimensions = Dimensions;
};

/**
 * @brief 定长数值向量
 * @tparam Ty 分量类型(整型或浮点型)
 * @tparam Dimensions 维度数, 至少为 1
 * @note 分量按连续内存存储, 布局与 Ty[Dimensions] 兼容;
 *       operator[] 不进行越界检查(性能优先)
 */
template <Arithmetic Ty, size_t Dimensions>
struct Vector
{
    static_assert(Dimensions > 0, "A vector must have at least one component.");

    using value_type = Ty;
    using reference = value_type&;
    using const_reference = value_type const&;
    using size_type = size_t;
    // 长度/归一化使用的实类型: 浮点向量取自身, 整型向量提升为 float
    using real_type = std::common_type_t<value_type, float>;

    static constexpr size_type dimensions = Dimensions;

    std::array<value_type, dimensions> Coordinates {};

    constexpr Vector() = default;

    /**
     * @brief 用单个值填充全部分量
     * @param Value 填充值
     */
    explicit constexpr Vector(value_type Value)
    {
        Coordinates.fill(Value);
    }

    /**
     * @brief 从 std::array 构造(允许其它算术类型, 隐式转换)
     * @tparam Other 源分量类型
     * @param Values 源分量数组
     */
    template <Arithmetic Other>
        requires std::convertible_to<Other, value_type>
    constexpr Vector(std::array<Other, dimensions> const& Values)
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] = static_cast<value_type>(Values[Index]);
        }
    }

    /**
     * @brief 从 C 数组构造(允许其它算术类型, 隐式转换)
     * @tparam Other 源分量类型
     * @param Values 源分量数组
     */
    template <Arithmetic Other>
        requires std::convertible_to<Other, value_type>
    constexpr Vector(Other const (&Values)[dimensions])
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] = static_cast<value_type>(Values[Index]);
        }
    }

    /**
     * @brief 从逐分量参数构造, 参数个数必须等于维度数
     * @tparam Components 分量参数类型(均可转换为 value_type)
     * @param Values 各分量值
     */
    template <typename... Components>
        requires (sizeof...(Components) == dimensions) && (std::convertible_to<Components, value_type> && ...)
    constexpr Vector(Components&&... Values)
        : Coordinates {static_cast<value_type>(std::forward<Components>(Values))...}
    {
    }

    [[nodiscard]] constexpr reference operator[](size_type Index) noexcept
    {
        return Coordinates[Index];
    }

    [[nodiscard]] constexpr const_reference operator[](size_type Index) const noexcept
    {
        return Coordinates[Index];
    }

    [[nodiscard]] constexpr reference x() noexcept requires (dimensions >= 1) { return Coordinates[0]; }
    [[nodiscard]] constexpr const_reference x() const noexcept requires (dimensions >= 1) { return Coordinates[0]; }
    [[nodiscard]] constexpr reference y() noexcept requires (dimensions >= 2) { return Coordinates[1]; }
    [[nodiscard]] constexpr const_reference y() const noexcept requires (dimensions >= 2) { return Coordinates[1]; }
    [[nodiscard]] constexpr reference z() noexcept requires (dimensions >= 3) { return Coordinates[2]; }
    [[nodiscard]] constexpr const_reference z() const noexcept requires (dimensions >= 3) { return Coordinates[2]; }
    [[nodiscard]] constexpr reference w() noexcept requires (dimensions >= 4) { return Coordinates[3]; }
    [[nodiscard]] constexpr const_reference w() const noexcept requires (dimensions >= 4) { return Coordinates[3]; }

    /**
     * @brief 用单个值填充的向量
     * @param Value 填充值
     * @return 全部分量为 Value 的向量
     */
    [[nodiscard]] static constexpr Vector fill(value_type Value) noexcept
    {
        return Vector(Value);
    }

    /**
     * @brief 零向量
     */
    [[nodiscard]] static constexpr Vector zero() noexcept
    {
        return Vector(value_type {});
    }

    /**
     * @brief 全 1 向量
     */
    [[nodiscard]] static constexpr Vector one() noexcept
    {
        return Vector(value_type {1});
    }

    /**
     * @brief 全分量为该类型最小值的向量
     */
    [[nodiscard]] static constexpr Vector min() noexcept
    {
        return Vector(std::numeric_limits<value_type>::lowest());
    }

    /**
     * @brief 全分量为该类型最大值的向量
     */
    [[nodiscard]] static constexpr Vector max() noexcept
    {
        return Vector(std::numeric_limits<value_type>::max());
    }

    /**
     * @brief 指定轴的单位向量(仅该轴分量为 Magnitude)
     * @param Axis 轴索引; 越界时返回零向量
     * @param Magnitude 该轴分量值; 默认 1
     */
    [[nodiscard]] static constexpr Vector axis(size_type Axis, value_type Magnitude = value_type {1}) noexcept
    {
        Vector Result {};
        if (Axis < dimensions) {
            Result[Axis] = Magnitude;
        }
        return Result;
    }

    [[nodiscard]] static constexpr Vector axisX() noexcept requires (dimensions >= 1) { return axis(0); }
    [[nodiscard]] static constexpr Vector axisY() noexcept requires (dimensions >= 2) { return axis(1); }
    [[nodiscard]] static constexpr Vector axisZ() noexcept requires (dimensions >= 3) { return axis(2); }
    [[nodiscard]] static constexpr Vector axisW() noexcept requires (dimensions >= 4) { return axis(3); }

    [[nodiscard]] constexpr Vector operator+() const noexcept
    {
        return *this;
    }

    [[nodiscard]] constexpr Vector operator-() const noexcept
    {
        Vector Result {};
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Result[Index] = -Coordinates[Index];
        }
        return Result;
    }

    constexpr Vector& operator+=(Vector const& Other) noexcept
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] += Other[Index];
        }
        return *this;
    }

    constexpr Vector& operator-=(Vector const& Other) noexcept
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] -= Other[Index];
        }
        return *this;
    }

    constexpr Vector& operator*=(Vector const& Other) noexcept
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] *= Other[Index];
        }
        return *this;
    }

    constexpr Vector& operator/=(Vector const& Other) noexcept
    {
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Coordinates[Index] /= Other[Index];
        }
        return *this;
    }

    constexpr Vector& operator+=(value_type Value) noexcept
    {
        for (value_type& Component : Coordinates) {
            Component += Value;
        }
        return *this;
    }

    constexpr Vector& operator-=(value_type Value) noexcept
    {
        for (value_type& Component : Coordinates) {
            Component -= Value;
        }
        return *this;
    }

    constexpr Vector& operator*=(value_type Value) noexcept
    {
        for (value_type& Component : Coordinates) {
            Component *= Value;
        }
        return *this;
    }

    constexpr Vector& operator/=(value_type Value) noexcept
    {
        for (value_type& Component : Coordinates) {
            Component /= Value;
        }
        return *this;
    }

    /**
     * @brief 长度的平方(各分量平方和)
     */
    [[nodiscard]] constexpr value_type lengthSquared() const noexcept
    {
        value_type Result {};
        for (value_type const Component : Coordinates) {
            Result += Component * Component;
        }
        return Result;
    }

    /**
     * @brief 点积
     * @param Other 另一向量
     */
    [[nodiscard]] constexpr value_type dot(Vector const& Other) const noexcept
    {
        value_type Result {};
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Result += Coordinates[Index] * Other[Index];
        }
        return Result;
    }

    /**
     * @brief 向量长度(模)
     * @return 浮点/整型分别返回对应实类型的长度
     */
    [[nodiscard]] constexpr real_type length() const noexcept
    {
        return std::sqrt(static_cast<real_type>(lengthSquared()));
    }

    /**
     * @brief 返回归一化副本
     * @param Fallback 长度过小时(退化向量)返回的回退值; 默认零向量
     * @return 单位向量; 退化时返回 Fallback
     */
    [[nodiscard]] constexpr Vector normalized(Vector const& Fallback = Vector {}) const noexcept
        requires std::floating_point<value_type>
    {
        real_type const Length = length();
        if (Length <= Tiny) {
            return Fallback;
        }
        return *this / static_cast<value_type>(Length);
    }

    /**
     * @brief 原地归一化
     * @return *this; 退化时保持原值
     */
    constexpr Vector& normalize() noexcept
        requires std::floating_point<value_type>
    {
        real_type const Length = length();
        if (Length > Tiny) {
            *this /= static_cast<value_type>(Length);
        }
        return *this;
    }

    /**
     * @brief 转换为元组
     */
    [[nodiscard]] constexpr auto asTuple() const noexcept
    {
        return std::apply([](auto const&... Components) { return std::make_tuple(Components...); }, Coordinates);
    }

    /**
     * @brief 点积(自由函数形式)
     */
    [[nodiscard]] static constexpr value_type dot(Vector const& Left, Vector const& Right) noexcept
    {
        return Left.dot(Right);
    }

    /**
     * @brief 三维叉积
     */
    [[nodiscard]] static constexpr Vector cross(Vector const& Left, Vector const& Right) noexcept
        requires (dimensions == 3)
    {
        return Vector {
            Left[1] * Right[2] - Left[2] * Right[1],
            Left[2] * Right[0] - Left[0] * Right[2],
            Left[0] * Right[1] - Left[1] * Right[0],
        };
    }

    /**
     * @brief 二维叉积(返回标量 z 分量)
     */
    [[nodiscard]] static constexpr value_type cross(Vector const& Left, Vector const& Right) noexcept
        requires (dimensions == 2)
    {
        return Left[0] * Right[1] - Left[1] * Right[0];
    }
};

template <Arithmetic First, Arithmetic... Rest>
Vector(First, Rest...) -> Vector<std::common_type_t<First, Rest...>, 1 + sizeof...(Rest)>;

template <Arithmetic Ty, size_t Dimensions>
Vector(std::array<Ty, Dimensions> const&) -> Vector<Ty, Dimensions>;

template <Arithmetic Ty, size_t Dimensions>
Vector(Ty const (&)[Dimensions]) -> Vector<Ty, Dimensions>;

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr bool operator==(Vector<Ty, Dimensions> const& Left, Vector<Ty, Dimensions> const& Right) noexcept
{
    return Left.Coordinates == Right.Coordinates;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator+(Vector<Ty, Dimensions> Left, Vector<Ty, Dimensions> const& Right) noexcept
{
    return Left += Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator-(Vector<Ty, Dimensions> Left, Vector<Ty, Dimensions> const& Right) noexcept
{
    return Left -= Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator*(Vector<Ty, Dimensions> Left, Vector<Ty, Dimensions> const& Right) noexcept
{
    return Left *= Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator/(Vector<Ty, Dimensions> Left, Vector<Ty, Dimensions> const& Right) noexcept
{
    return Left /= Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator+(Vector<Ty, Dimensions> Left, Ty Right) noexcept
{
    return Left += Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator+(Ty Left, Vector<Ty, Dimensions> Right) noexcept
{
    return Right += Left;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator-(Vector<Ty, Dimensions> Left, Ty Right) noexcept
{
    return Left -= Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator-(Ty Left, Vector<Ty, Dimensions> Right) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Right[Index] = Left - Right[Index];
    }
    return Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator*(Vector<Ty, Dimensions> Left, Ty Right) noexcept
{
    return Left *= Right;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator*(Ty Left, Vector<Ty, Dimensions> Right) noexcept
{
    return Right *= Left;
}

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator/(Vector<Ty, Dimensions> Left, Ty Right) noexcept
{
    return Left /= Right;
}

using Vec1f = Vector<float, 1>;
using Vec2f = Vector<float, 2>;
using Vec3f = Vector<float, 3>;
using Vec4f = Vector<float, 4>;
using Vec1i = Vector<int32_t, 1>;
using Vec2i = Vector<int32_t, 2>;
using Vec3i = Vector<int32_t, 3>;
using Vec4i = Vector<int32_t, 4>;

/**
 * @brief 判断两个三维向量是否近似平行(缩放不变)
 * @param Left 左向量
 * @param Right 右向量
 * @param Tolerance 相对容差(角度判据); 默认 Tiny
 * @note 判据 |cross(Left,Right)| <= Tolerance * |Left| * |Right|
 */
[[nodiscard]] inline bool isParallel(Vec3f const& Left, Vec3f const& Right, float Tolerance = Tiny) noexcept
{
    return Vec3f::cross(Left, Right).length() <= Tolerance * Left.length() * Right.length();
}

/**
 * @brief 判断两个二维向量是否近似平行(缩放不变)
 */
[[nodiscard]] inline bool isParallel(Vec2f const& Left, Vec2f const& Right, float Tolerance = Tiny) noexcept
{
    return std::abs(Vec2f::cross(Left, Right)) <= Tolerance * Left.length() * Right.length();
}

/**
 * @brief 判断两个三维向量是否近似垂直(缩放不变)
 * @note 判据 |dot(Left,Right)| <= Tolerance * |Left| * |Right|
 */
[[nodiscard]] inline bool isVertical(Vec3f const& Left, Vec3f const& Right, float Tolerance = Tiny) noexcept
{
    return std::abs(Left.dot(Right)) <= Tolerance * Left.length() * Right.length();
}

/**
 * @brief 判断两个二维向量是否近似垂直(缩放不变)
 */
[[nodiscard]] inline bool isVertical(Vec2f const& Left, Vec2f const& Right, float Tolerance = Tiny) noexcept
{
    return std::abs(Left.dot(Right)) <= Tolerance * Left.length() * Right.length();
}

} // namespace pictor::infra
