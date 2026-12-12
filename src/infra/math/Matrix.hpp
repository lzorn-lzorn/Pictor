#pragma once

#include "MathCommon.hpp"
#include "Vector.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace infra
{

/**
 * @brief 行优先存储的定长矩阵
 * @tparam Ty 元素类型(整型或浮点型)
 * @tparam Rows 行数, 至少为 1
 * @tparam Columns 列数, 默认等于行数(方阵), 至少为 1
 * @note 存储为 std::array<std::array<Ty, Columns>, Rows>, 行优先;
 *       operator[] 返回整行, 不进行越界检查(性能优先)
 */
template <Arithmetic Ty, size_t Rows, size_t Columns = Rows>
struct Matrix
{
    static_assert(Rows > 0 && Columns > 0, "A matrix must have at least one row and one column.");

    using value_type = Ty;
    using row_type = std::array<value_type, Columns>;
    using storage_type = std::array<row_type, Rows>;

    static constexpr size_t rows = Rows;
    static constexpr size_t columns = Columns;

    storage_type Elements {};

    [[nodiscard]] constexpr row_type& operator[](size_t Row) noexcept
    {
        return Elements[Row];
    }

    [[nodiscard]] constexpr row_type const& operator[](size_t Row) const noexcept
    {
        return Elements[Row];
    }

    /**
     * @brief 零矩阵
     */
    [[nodiscard]] static constexpr Matrix zero() noexcept
    {
        return Matrix {};
    }

    /**
     * @brief 全 1 矩阵
     */
    [[nodiscard]] static constexpr Matrix one() noexcept
    {
        Matrix Result {};
        for (row_type& Row : Result.Elements) {
            Row.fill(value_type {1});
        }
        return Result;
    }

    /**
     * @brief 单位矩阵(仅方阵可用)
     */
    [[nodiscard]] static constexpr Matrix identity() noexcept
        requires (Rows == Columns)
    {
        Matrix Result {};
        for (size_t Index = 0; Index < Rows; ++Index) {
            Result.Elements[Index][Index] = value_type {1};
        }
        return Result;
    }

    constexpr Matrix& operator+=(Matrix const& Other) noexcept
    {
        for (size_t Row = 0; Row < Rows; ++Row) {
            for (size_t Column = 0; Column < Columns; ++Column) {
                Elements[Row][Column] += Other.Elements[Row][Column];
            }
        }
        return *this;
    }

    constexpr Matrix& operator-=(Matrix const& Other) noexcept
    {
        for (size_t Row = 0; Row < Rows; ++Row) {
            for (size_t Column = 0; Column < Columns; ++Column) {
                Elements[Row][Column] -= Other.Elements[Row][Column];
            }
        }
        return *this;
    }

    constexpr Matrix& operator*=(value_type Scalar) noexcept
    {
        for (row_type& Row : Elements) {
            for (value_type& Value : Row) {
                Value *= Scalar;
            }
        }
        return *this;
    }

    constexpr Matrix& operator/=(value_type Scalar) noexcept
    {
        for (row_type& Row : Elements) {
            for (value_type& Value : Row) {
                Value /= Scalar;
            }
        }
        return *this;
    }

    /**
     * @brief 转置(支持非方阵, 返回行列互换的新矩阵)
     */
    [[nodiscard]] constexpr Matrix<Ty, Columns, Rows> transpose() const noexcept
    {
        Matrix<Ty, Columns, Rows> Result {};
        for (size_t Row = 0; Row < Rows; ++Row) {
            for (size_t Column = 0; Column < Columns; ++Column) {
                Result.Elements[Column][Row] = Elements[Row][Column];
            }
        }
        return Result;
    }
};

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr bool operator==(Matrix<Ty, Rows, Columns> const& Left, Matrix<Ty, Rows, Columns> const& Right) noexcept
{
    return Left.Elements == Right.Elements;
}

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator+(
    Matrix<Ty, Rows, Columns> Left,
    Matrix<Ty, Rows, Columns> const& Right) noexcept
{
    return Left += Right;
}

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator-(
    Matrix<Ty, Rows, Columns> Left,
    Matrix<Ty, Rows, Columns> const& Right) noexcept
{
    return Left -= Right;
}

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator*(
    Matrix<Ty, Rows, Columns> Left,
    Ty Scalar) noexcept
{
    return Left *= Scalar;
}

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator*(
    Ty Scalar,
    Matrix<Ty, Rows, Columns> Right) noexcept
{
    return Right *= Scalar;
}

template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator/(
    Matrix<Ty, Rows, Columns> Left,
    Ty Scalar) noexcept
{
    return Left /= Scalar;
}

/**
 * @brief 矩阵乘法: (Rows x Middle) * (Middle x Columns) -> (Rows x Columns)
 * @note 内维循环变量用 K(不遮蔽模板参数 Middle, 修复 "Middle < Middle" 恒假);
 *       单位矩阵乘自身 = 单位矩阵.
 */
template <Arithmetic Ty, size_t Rows, size_t Middle, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> multiply(
    Matrix<Ty, Rows, Middle> const& Left,
    Matrix<Ty, Middle, Columns> const& Right) noexcept
{
    Matrix<Ty, Rows, Columns> Result {};
    for (size_t Row = 0; Row < Rows; ++Row) {
        for (size_t K = 0; K < Middle; ++K) {
            for (size_t Column = 0; Column < Columns; ++Column) {
                // 左矩阵第 Row 行 × 右矩阵第 Column 列, 内维 K 累加
                Result.Elements[Row][Column] += Left.Elements[Row][K] * Right.Elements[K][Column];
            }
        }
    }
    return Result;
}

template <Arithmetic Ty, size_t Rows, size_t Middle, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> operator*(
    Matrix<Ty, Rows, Middle> const& Left,
    Matrix<Ty, Middle, Columns> const& Right) noexcept
{
    return multiply(Left, Right);
}

/**
 * @brief 矩阵乘列向量: (Rows x Columns) * Vector<Columns> -> Vector<Rows>
 */
template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Vector<Ty, Rows> operator*(
    Matrix<Ty, Rows, Columns> const& Left,
    Vector<Ty, Columns> const& Right) noexcept
{
    Vector<Ty, Rows> Result {};
    for (size_t Row = 0; Row < Rows; ++Row) {
        for (size_t Column = 0; Column < Columns; ++Column) {
            Result[Row] += Left.Elements[Row][Column] * Right[Column];
        }
    }
    return Result;
}

/**
 * @brief 行向量乘矩阵: Vector<Rows> * (Rows x Columns) -> Vector<Columns>
 */
template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Vector<Ty, Columns> operator*(
    Vector<Ty, Rows> const& Left,
    Matrix<Ty, Rows, Columns> const& Right) noexcept
{
    Vector<Ty, Columns> Result {};
    for (size_t Column = 0; Column < Columns; ++Column) {
        for (size_t Row = 0; Row < Rows; ++Row) {
            Result[Column] += Left[Row] * Right.Elements[Row][Column];
        }
    }
    return Result;
}

using Mat2i = Matrix<int32_t, 2>;
using Mat2f = Matrix<float, 2>;
using Mat3i = Matrix<int32_t, 3>;
using Mat3f = Matrix<float, 3>;
using Mat4i = Matrix<int32_t, 4>;
using Mat4f = Matrix<float, 4>;
using Matrix4x4 = Mat4f;

} // namespace infra
