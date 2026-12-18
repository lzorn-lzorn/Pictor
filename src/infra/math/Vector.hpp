#pragma once

//
// Vector.hpp — 定长数值向量
//
// 设计约定:
//   * 分量连续存储, 布局与 Ty[Dimensions] 兼容(operator[] 无越界检查, 性能优先);
//   * 尺寸恰为 16 字节整数倍的类型(Vec4f/Vec4i 等)自动 16 字节对齐, 供 SIMD 加载;
//   * 整型向量的长度平方/点积在提升的实类型中累加, 防止整型溢出 UB;
//   * normalize 判退化用平方长度与 Epsilon^2 比较(阈值 ~1.19e-7, 与 GLM 一致),
//     仅舍弃真正退化的方向; 非有限输入(NaN)直接传播;
//   * operator== 是精确比较, 浮点近似比较请用 isNearlyEqual(Vec, Vec)。
//

#include "MathCommon.hpp"
#include "MathFast.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace infra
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

namespace detail
{
/**
 * @brief 饱和数值转换: 浮点 -> 整型越界时饱和到目标类型极值(避免转换 UB)
 */
template <typename To, typename From>
[[nodiscard]] constexpr To saturatingCast(From Value) noexcept
{
    if constexpr (std::is_floating_point_v<From> && std::is_integral_v<To>) {
        constexpr long double Min = static_cast<long double>(std::numeric_limits<To>::min());
        constexpr long double Max = static_cast<long double>(std::numeric_limits<To>::max());
        if (static_cast<long double>(Value) >= Max) {
            return std::numeric_limits<To>::max();
        }
        if (static_cast<long double>(Value) <= Min) {
            return std::numeric_limits<To>::min();
        }
        return static_cast<To>(Value);
    }
    else {
        return static_cast<To>(Value);
    }
}
} // namespace detail

/**
 * @brief 定长数值向量
 * @tparam Ty 分量类型(整型或浮点型)
 * @tparam Dimensions 维度数, 至少为 1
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
    // 尺寸为 16 的整数倍时提升为 16 字节对齐(SIMD 友好); 布局尺寸不变
    static constexpr size_type StorageAlignment =
        (sizeof(std::array<value_type, dimensions>) % 16 == 0)
            ? 16
            : alignof(std::array<value_type, dimensions>);

    alignas(StorageAlignment) std::array<value_type, dimensions> Coordinates {};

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
     * @brief 底层连续存储指针(缓冲上传/序列化互操作)
     */
    [[nodiscard]] constexpr value_type* data() noexcept { return Coordinates.data(); }
    [[nodiscard]] constexpr value_type const* data() const noexcept { return Coordinates.data(); }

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
     * @note 整型向量在提升的实类型中累加, 避免整型溢出 UB; 结果经饱和转换
     *       转回 value_type(超出整型范围时饱和到极值)
     */
    [[nodiscard]] constexpr value_type lengthSquared() const noexcept
    {
        real_type Result {};
        for (value_type const Component : Coordinates) {
            Result += static_cast<real_type>(Component) * static_cast<real_type>(Component);
        }
        return detail::saturatingCast<value_type>(Result);
    }

    /**
     * @brief 点积
     * @param Other 另一向量
     * @note 整型向量在提升的实类型中累加, 避免整型溢出 UB; 结果饱和转换
     */
    [[nodiscard]] constexpr value_type dot(Vector const& Other) const noexcept
    {
        real_type Result {};
        for (size_type Index = 0; Index < dimensions; ++Index) {
            Result += static_cast<real_type>(Coordinates[Index]) * static_cast<real_type>(Other[Index]);
        }
        return detail::saturatingCast<value_type>(Result);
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
     * @brief 到另一向量的距离
     */
    [[nodiscard]] constexpr real_type distance(Vector const& Other) const noexcept
    {
        return (*this - Other).length();
    }

    /**
     * @brief 到另一向量距离的平方(避免 sqrt, 比较距离时优先使用)
     */
    [[nodiscard]] constexpr value_type distanceSquared(Vector const& Other) const noexcept
    {
        return (*this - Other).lengthSquared();
    }

    /**
     * @brief 返回归一化副本
     * @param Fallback 长度过小时(退化向量)返回的回退值; 默认零向量
     * @return 单位向量; 退化时返回 Fallback
     * @note 判据 lengthSquared <= Epsilon^2(长度 ~1.19e-7); 乘倒数而非逐分量除法
     */
    [[nodiscard]] constexpr Vector normalized(Vector const& Fallback = Vector {}) const noexcept
        requires std::floating_point<value_type>
    {
        real_type const LengthSquared = static_cast<real_type>(lengthSquared());
        if (LengthSquared <= static_cast<real_type>(EpsilonSquared)) {
            return Fallback;
        }
        return *this * static_cast<value_type>(real_type {1} / std::sqrt(LengthSquared));
    }

    /**
     * @brief 原地归一化
     * @return *this; 退化时保持原值
     */
    constexpr Vector& normalize() noexcept
        requires std::floating_point<value_type>
    {
        real_type const LengthSquared = static_cast<real_type>(lengthSquared());
        if (LengthSquared > static_cast<real_type>(EpsilonSquared)) {
            *this *= static_cast<value_type>(real_type {1} / std::sqrt(LengthSquared));
        }
        return *this;
    }

    /**
     * @brief 返回归一化副本(快速近似: 倒数平方根近似)
     * @param Fallback 退化时返回的回退值; 默认零向量
     * @note 相对误差: NEON 硬件路径 < 1e-6, 标量路径 < 5e-4(见 MathFast.hpp)。
     *       适用场景: 除法延迟主导的标量路径(如 x86)或允许末位误差的热路径;
     *       可被编译器向量化的批量归一化在 Apple Silicon 上精确版可能更快, 以基准为准
     */
    [[nodiscard]] Vector normalizedFast(Vector const& Fallback = Vector {}) const noexcept
        requires std::floating_point<value_type>
    {
        real_type const LengthSquared = static_cast<real_type>(lengthSquared());
        if (LengthSquared <= static_cast<real_type>(EpsilonSquared)) {
            return Fallback;
        }
        return *this * static_cast<value_type>(fastInverseSqrt(static_cast<float>(LengthSquared)));
    }

    /**
     * @brief 原地归一化(快速近似); 退化时保持原值
     */
    Vector& normalizeFast() noexcept
        requires std::floating_point<value_type>
    {
        real_type const LengthSquared = static_cast<real_type>(lengthSquared());
        if (LengthSquared > static_cast<real_type>(EpsilonSquared)) {
            *this *= static_cast<value_type>(fastInverseSqrt(static_cast<float>(LengthSquared)));
        }
        return *this;
    }

    /**
     * @brief 线性插值: (1-T)*this + T*Other
     */
    [[nodiscard]] constexpr Vector lerp(Vector const& Other, real_type T) const noexcept
        requires std::floating_point<value_type>
    {
        return *this * static_cast<value_type>(real_type {1} - T) + Other * static_cast<value_type>(T);
    }

    /**
     * @brief 向目标移动: 以不超过 MaxDelta 的步长朝 Target 前进
     * @return 距离不超过 MaxDelta 时返回 Target 本身
     */
    [[nodiscard]] constexpr Vector moveTowards(Vector const& Target, real_type MaxDelta) const noexcept
        requires std::floating_point<value_type>
    {
        Vector const Delta = Target - *this;
        real_type const Distance = Delta.length();
        if (Distance <= MaxDelta || Distance <= static_cast<real_type>(Epsilon)) {
            return Target;
        }
        return *this + Delta * static_cast<value_type>(MaxDelta / Distance);
    }

    /**
     * @brief 关于法线反射(法线应为单位向量)
     * @param Normal 单位法线
     * @return 反射后的向量
     */
    [[nodiscard]] constexpr Vector reflect(Vector const& Normal) const noexcept
        requires std::floating_point<value_type>
    {
        return *this - Normal * static_cast<value_type>(real_type {2} * static_cast<real_type>(dot(Normal)));
    }

    /**
     * @brief 折射(Snell 定律)
     * @param Normal 单位法线(指向入射介质一侧)
     * @param Eta 入射介质折射率 / 出射介质折射率
     * @return 折射向量; 全反射时返回零向量
     */
    [[nodiscard]] constexpr Vector refract(Vector const& Normal, real_type Eta) const noexcept
        requires std::floating_point<value_type>
    {
        real_type const CosTheta = std::min(static_cast<real_type>(dot(Normal)), real_type {1});
        real_type const K = real_type {1} - Eta * Eta * (real_type {1} - CosTheta * CosTheta);
        if (K < real_type {}) {
            return Vector {}; // 全反射
        }
        return *this * static_cast<value_type>(Eta)
             - Normal * static_cast<value_type>(Eta * CosTheta + std::sqrt(K));
    }

    /**
     * @brief 投影到另一向量上
     * @param On 投影目标(退化时返回零向量)
     */
    [[nodiscard]] constexpr Vector project(Vector const& On) const noexcept
        requires std::floating_point<value_type>
    {
        real_type const Denominator = static_cast<real_type>(On.lengthSquared());
        if (Denominator <= static_cast<real_type>(EpsilonSquared)) {
            return Vector {};
        }
        return On * static_cast<value_type>(static_cast<real_type>(dot(On)) / Denominator);
    }

    /**
     * @brief 投影到法线定义的平面上(法线应为单位向量)
     */
    [[nodiscard]] constexpr Vector projectOnPlane(Vector const& Normal) const noexcept
        requires std::floating_point<value_type>
    {
        return *this - project(Normal);
    }

    /**
     * @brief 各分量之和
     */
    [[nodiscard]] constexpr value_type sum() const noexcept
    {
        value_type Result {};
        for (value_type const Component : Coordinates) {
            Result += Component;
        }
        return Result;
    }

    /**
     * @brief 最小分量值
     */
    [[nodiscard]] constexpr value_type minComponent() const noexcept
    {
        value_type Result = Coordinates[0];
        for (size_type Index = 1; Index < dimensions; ++Index) {
            Result = (std::min)(Result, Coordinates[Index]);
        }
        return Result;
    }

    /**
     * @brief 最大分量值
     */
    [[nodiscard]] constexpr value_type maxComponent() const noexcept
    {
        value_type Result = Coordinates[0];
        for (size_type Index = 1; Index < dimensions; ++Index) {
            Result = (std::max)(Result, Coordinates[Index]);
        }
        return Result;
    }

    /**
     * @brief 转换为元组
     */
    [[nodiscard]] constexpr auto asTuple() const noexcept
    {
        return std::apply([](auto const&... Components) { return std::make_tuple(Components...); }, Coordinates);
    }

    /**
     * @brief 格式化为 "(x, y, ...)" 字符串(shortest round-trip 格式, 调试/日志)
     */
    [[nodiscard]] std::string toString() const
    {
        std::string Result;
        Result.reserve(dimensions * 8 + 4);
        Result += '(';
        char Buffer[64];
        for (size_type Index = 0; Index < dimensions; ++Index) {
            auto const [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Coordinates[Index]);
            Result.append(Buffer, static_cast<size_t>(Ptr - Buffer));
            if (Index + 1 < dimensions) {
                Result += ", ";
            }
        }
        Result += ')';
        return Result;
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

template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> operator/(Ty Left, Vector<Ty, Dimensions> Right) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Right[Index] = Left / Right[Index];
    }
    return Right;
}

// ===========================================================================
// 逐分量自由函数(避免与静态工厂 min()/max() 混淆, 取名 componentMin/Max)
// ===========================================================================

/**
 * @brief 两个向量的逐分量最小值
 */
template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> componentMin(
    Vector<Ty, Dimensions> const& Left,
    Vector<Ty, Dimensions> const& Right) noexcept
{
    Vector<Ty, Dimensions> Result {};
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Result[Index] = (std::min)(Left[Index], Right[Index]);
    }
    return Result;
}

/**
 * @brief 两个向量的逐分量最大值
 */
template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> componentMax(
    Vector<Ty, Dimensions> const& Left,
    Vector<Ty, Dimensions> const& Right) noexcept
{
    Vector<Ty, Dimensions> Result {};
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Result[Index] = (std::max)(Left[Index], Right[Index]);
    }
    return Result;
}

/**
 * @brief 逐分量绝对值
 */
template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> abs(Vector<Ty, Dimensions> Value) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        if constexpr (std::unsigned_integral<Ty>) {
            // 无符号本身非负, 无需处理
        }
        else {
            Value[Index] = Value[Index] < Ty {} ? -Value[Index] : Value[Index];
        }
    }
    return Value;
}

/**
 * @brief 逐分量向下取整(仅浮点向量)
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> floor(Vector<Ty, Dimensions> Value) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::floor(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量向上取整(仅浮点向量)
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> ceil(Vector<Ty, Dimensions> Value) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::ceil(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量四舍五入(仅浮点向量)
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> round(Vector<Ty, Dimensions> Value) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::round(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量钳位(标量上下界)
 */
template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> clamp(
    Vector<Ty, Dimensions> Value,
    Ty MinValue,
    Ty MaxValue) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::clamp(Value[Index], MinValue, MaxValue);
    }
    return Value;
}

/**
 * @brief 逐分量钳位(向量上下界)
 */
template <Arithmetic Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> clamp(
    Vector<Ty, Dimensions> Value,
    Vector<Ty, Dimensions> const& MinValue,
    Vector<Ty, Dimensions> const& MaxValue) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::clamp(Value[Index], MinValue[Index], MaxValue[Index]);
    }
    return Value;
}

/**
 * @brief 向量线性插值
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] constexpr Vector<Ty, Dimensions> lerp(
    Vector<Ty, Dimensions> const& Left,
    Vector<Ty, Dimensions> const& Right,
    Ty T) noexcept
{
    return Left.lerp(Right, T);
}

/**
 * @brief 浮点向量的近似相等(逐分量相对+绝对混合判据, 与标量版一致)
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] constexpr bool isNearlyEqual(
    Vector<Ty, Dimensions> const& Left,
    Vector<Ty, Dimensions> const& Right,
    Ty Tolerance = static_cast<Ty>(Tiny)) noexcept
{
    for (size_t Index = 0; Index < Dimensions; ++Index) {
        if (!isNearlyEqual(Left[Index], Right[Index], Tolerance)) {
            return false;
        }
    }
    return true;
}

/**
 * @brief 两个向量之间的夹角(弧度, [0, π])
 * @param Left 左向量
 * @param Right 右向量
 * @return 夹角; 任一向量退化时返回 0
 */
template <std::floating_point Ty, size_t Dimensions>
[[nodiscard]] Ty angleBetween(
    Vector<Ty, Dimensions> const& Left,
    Vector<Ty, Dimensions> const& Right) noexcept
{
    Ty const LengthSquaredProduct = Left.lengthSquared() * Right.lengthSquared();
    if (LengthSquaredProduct <= static_cast<Ty>(EpsilonSquared)) {
        return Ty {};
    }
    Ty const CosAngle = std::clamp(
        static_cast<Ty>(Left.dot(Right)) / std::sqrt(LengthSquaredProduct), Ty {-1}, Ty {1});
    return std::acos(CosAngle);
}

// ===========================================================================
// 类型别名
// ===========================================================================

using Vec1f = Vector<float, 1>;
using Vec2f = Vector<float, 2>;
using Vec3f = Vector<float, 3>;
using Vec4f = Vector<float, 4>;
using Vec1i = Vector<int32_t, 1>;
using Vec2i = Vector<int32_t, 2>;
using Vec3i = Vector<int32_t, 3>;
using Vec4i = Vector<int32_t, 4>;
using Vec1u = Vector<uint32_t, 1>;
using Vec2u = Vector<uint32_t, 2>;
using Vec3u = Vector<uint32_t, 3>;
using Vec4u = Vector<uint32_t, 4>;
using Vec1d = Vector<double, 1>;
using Vec2d = Vector<double, 2>;
using Vec3d = Vector<double, 3>;
using Vec4d = Vector<double, 4>;

/**
 * @brief 判断两个三维向量是否近似平行(缩放不变)
 * @param Left 左向量
 * @param Right 右向量
 * @param Tolerance 相对容差(角度判据); 默认 Tiny
 * @note 判据 |cross|^2 <= Tolerance^2 * |Left|^2 * |Right|^2(平方形式, 免 sqrt);
 *       任一向量退化(近零)时返回 false
 */
[[nodiscard]] inline bool isParallel(Vec3f const& Left, Vec3f const& Right, float Tolerance = Tiny) noexcept
{
    float const LeftLengthSquared = Left.lengthSquared();
    float const RightLengthSquared = Right.lengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    return Vec3f::cross(Left, Right).lengthSquared()
        <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个二维向量是否近似平行(缩放不变)
 * @note 退化(近零)向量返回 false
 */
[[nodiscard]] inline bool isParallel(Vec2f const& Left, Vec2f const& Right, float Tolerance = Tiny) noexcept
{
    float const LeftLengthSquared = Left.lengthSquared();
    float const RightLengthSquared = Right.lengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    float const Cross = Vec2f::cross(Left, Right);
    return Cross * Cross <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个三维向量是否近似垂直(缩放不变)
 * @note 判据 |dot|^2 <= Tolerance^2 * |Left|^2 * |Right|^2; 退化向量返回 false
 */
[[nodiscard]] inline bool isVertical(Vec3f const& Left, Vec3f const& Right, float Tolerance = Tiny) noexcept
{
    float const LeftLengthSquared = Left.lengthSquared();
    float const RightLengthSquared = Right.lengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    float const Dot = Left.dot(Right);
    return Dot * Dot <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个二维向量是否近似垂直(缩放不变)
 * @note 退化向量返回 false
 */
[[nodiscard]] inline bool isVertical(Vec2f const& Left, Vec2f const& Right, float Tolerance = Tiny) noexcept
{
    float const LeftLengthSquared = Left.lengthSquared();
    float const RightLengthSquared = Right.lengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    float const Dot = Left.dot(Right);
    return Dot * Dot <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

} // namespace infra
