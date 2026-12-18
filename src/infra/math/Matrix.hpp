#pragma once

//
// Matrix.hpp — 定长矩阵(行优先存储)
//
// 变换约定(引擎级, 与渲染器/着色器共享):
//   * 列向量约定: 变换写作 v' = M * v; 平移存放在第 3 列(最后一行前三个元素为 0);
//   * 右手坐标系, 摄像机看向 -Z;
//   * 存储为行优先(元素 [Row][Column], 内存中按行连续), 与 GPU 的 std140 列主序
//     不同 —— 上传 uniform 前请经 toColumnMajorArray() 转置(或着色器声明 row_major);
//   * 4x4 的逆/行列式对任意矩阵有效, 仿射变换建议用 Transform(TRS)的快速逆。
//
// 性能:
//   * Mat4f 运行时乘法经 simd::multiplyMat4 走 SSE2/AVX2+FMA/NEON 快速路径
//     (由 PICTOR_SIMD 编译选项注入指令集); 常量求值自动回落标量循环;
//   * 尺寸为 16 字节整数倍的类型自动 16 字节对齐。
//

#include "MathCommon.hpp"
#include "Simd.hpp"
#include "Vector.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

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
    static constexpr size_t StorageAlignment =
        (sizeof(storage_type) % 16 == 0) ? 16 : alignof(storage_type);

    alignas(StorageAlignment) storage_type Elements {};

    [[nodiscard]] constexpr row_type& operator[](size_t Row) noexcept
    {
        return Elements[Row];
    }

    [[nodiscard]] constexpr row_type const& operator[](size_t Row) const noexcept
    {
        return Elements[Row];
    }

    /**
     * @brief 底层连续存储指针(行优先, Rows*Columns 个元素)
     */
    [[nodiscard]] constexpr value_type* data() noexcept
    {
        return Elements[0].data();
    }

    [[nodiscard]] constexpr value_type const* data() const noexcept
    {
        return Elements[0].data();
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
     * @brief 方阵原地乘方阵: *this = *this * Other
     */
    constexpr Matrix& operator*=(Matrix const& Other) noexcept
        requires (Rows == Columns)
    {
        *this = multiply(*this, Other);
        return *this;
    }

    /**
     * @brief 转置(支持非方阵, 返回行列互换的新矩阵)
     */
    [[nodiscard]] constexpr Matrix<Ty, Columns, Rows> transpose() const noexcept
    {
        Matrix<Ty, Columns, Rows> Result {};
        if constexpr (Rows == 4 && Columns == 4 && std::same_as<Ty, float>) {
            if (!std::is_constant_evaluated() && simd::Enabled) {
                simd::transposeMat4(data(), Result.data());
                return Result;
            }
        }
        for (size_t Row = 0; Row < Rows; ++Row) {
            for (size_t Column = 0; Column < Columns; ++Column) {
                Result.Elements[Column][Row] = Elements[Row][Column];
            }
        }
        return Result;
    }

    /**
     * @brief 写出列主序数组(GPU std140 上传用)
     * @param Out 长度 Rows*Columns 的输出数组, 按列填充
     */
    constexpr void toColumnMajorArray(value_type (&Out)[Rows * Columns]) const noexcept
    {
        for (size_t Column = 0; Column < Columns; ++Column) {
            for (size_t Row = 0; Row < Rows; ++Row) {
                Out[Column * Rows + Row] = Elements[Row][Column];
            }
        }
    }

    // ========================================================================
    // 行列式与逆(方阵 2/3/4)
    // ========================================================================

    /**
     * @brief 行列式(2x2 / 3x3 / 4x4 方阵)
     */
    [[nodiscard]] constexpr value_type determinant() const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4))
    {
        if constexpr (Rows == 2) {
            return Elements[0][0] * Elements[1][1] - Elements[0][1] * Elements[1][0];
        }
        else if constexpr (Rows == 3) {
            return Elements[0][0] * (Elements[1][1] * Elements[2][2] - Elements[1][2] * Elements[2][1])
                 - Elements[0][1] * (Elements[1][0] * Elements[2][2] - Elements[1][2] * Elements[2][0])
                 + Elements[0][2] * (Elements[1][0] * Elements[2][1] - Elements[1][1] * Elements[2][0]);
        }
        else {
            // 按第一行余子式展开
            value_type Result {};
            for (size_t Column = 0; Column < 4; ++Column) {
                Matrix<Ty, 3, 3> Minor {};
                for (size_t Row = 1; Row < 4; ++Row) {
                    size_t OutColumn = 0;
                    for (size_t Col = 0; Col < 4; ++Col) {
                        if (Col == Column) {
                            continue;
                        }
                        Minor[Row - 1][OutColumn++] = Elements[Row][Col];
                    }
                }
                value_type const Cofactor = Minor.determinant();
                Result += (Column % 2 == 0 ? Cofactor : -Cofactor) * Elements[0][Column];
            }
            return Result;
        }
    }

    /**
     * @brief 尝试求逆; 奇异矩阵返回 false 且 Out 保持原值
     * @param Out 输出矩阵
     * @return 可逆返回 true
     */
    [[nodiscard]] constexpr bool tryInverse(Matrix& Out) const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4))
            && std::floating_point<value_type>
    {
        value_type const Det = determinant();
        if (!(std::abs(Det) > static_cast<value_type>(Epsilon))) {
            return false;
        }
        Out = inverseUnchecked(Det);
        return true;
    }

    /**
     * @brief 求逆(假设可逆); 奇异矩阵结果未定义, 请先用 tryInverse 检查
     */
    [[nodiscard]] constexpr Matrix inverse() const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4))
    {
        return inverseUnchecked(determinant());
    }

    // ========================================================================
    // 仿射变换构造(4x4 float)
    // ========================================================================

    /**
     * @brief 平移矩阵
     */
    [[nodiscard]] static Matrix translation(Vec3f const& Offset) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Matrix Result = identity();
        Result[0][3] = Offset.x();
        Result[1][3] = Offset.y();
        Result[2][3] = Offset.z();
        return Result;
    }

    /**
     * @brief 缩放矩阵
     */
    [[nodiscard]] static Matrix scaling(Vec3f const& Scale) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Matrix Result = identity();
        Result[0][0] = Scale.x();
        Result[1][1] = Scale.y();
        Result[2][2] = Scale.z();
        return Result;
    }

    /**
     * @brief 绕 X 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static Matrix rotationX(float Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        float const Sin = std::sin(Radians);
        float const Cos = std::cos(Radians);
        Matrix Result = identity();
        Result[1][1] = Cos;
        Result[1][2] = -Sin;
        Result[2][1] = Sin;
        Result[2][2] = Cos;
        return Result;
    }

    /**
     * @brief 绕 Y 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static Matrix rotationY(float Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        float const Sin = std::sin(Radians);
        float const Cos = std::cos(Radians);
        Matrix Result = identity();
        Result[0][0] = Cos;
        Result[0][2] = Sin;
        Result[2][0] = -Sin;
        Result[2][2] = Cos;
        return Result;
    }

    /**
     * @brief 绕 Z 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static Matrix rotationZ(float Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        float const Sin = std::sin(Radians);
        float const Cos = std::cos(Radians);
        Matrix Result = identity();
        Result[0][0] = Cos;
        Result[0][1] = -Sin;
        Result[1][0] = Sin;
        Result[1][1] = Cos;
        return Result;
    }

    /**
     * @brief 透视投影矩阵(右手系, 摄像机看向 -Z, 深度 0..1)
     * @param FovYRadians 垂直视场角(弧度)
     * @param Aspect 宽高比 (width / height)
     * @param Near 近裁剪面(> 0)
     * @param Far 远裁剪面(> Near)
     * @note 推导: z_c = F·z/(N-F) + NF/(N-F), w_c = -z; z=-N → 0, z=-F → 1
     */
    [[nodiscard]] static Matrix perspective(float FovYRadians, float Aspect, float Near, float Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        float const TanHalfFov = std::tan(FovYRadians * 0.5f);
        Matrix Result {};
        Result[0][0] = 1.0f / (Aspect * TanHalfFov);
        Result[1][1] = 1.0f / TanHalfFov;
        Result[2][2] = Far / (Near - Far);
        Result[2][3] = Near * Far / (Near - Far);
        Result[3][2] = -1.0f;
        return Result;
    }

    /**
     * @brief 反向 Z 透视投影(深度 1..0, 远平面精度极大改善, 现代引擎推荐)
     * @note Far 传 Infinity 即无限远平面版本; z_c = N·z/(F-N) + NF/(F-N), w_c = -z
     */
    [[nodiscard]] static Matrix perspectiveReversedZ(float FovYRadians, float Aspect, float Near, float Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        float const TanHalfFov = std::tan(FovYRadians * 0.5f);
        Matrix Result {};
        Result[0][0] = 1.0f / (Aspect * TanHalfFov);
        Result[1][1] = 1.0f / TanHalfFov;
        Result[2][2] = Far == Infinity<float> ? 0.0f : Near / (Far - Near);
        Result[2][3] = Far == Infinity<float> ? Near : Near * Far / (Far - Near);
        Result[3][2] = -1.0f;
        return Result;
    }

    /**
     * @brief 正交投影矩阵(右手系, 深度 0..1; Near/Far 为 -Z 方向的正距离)
     * @note z_ndc = (-z - Near) / (Far - Near), 与透视投影一致
     */
    [[nodiscard]] static Matrix ortho(float Left, float Right, float Bottom, float Top, float Near, float Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Matrix Result {};
        Result[0][0] = 2.0f / (Right - Left);
        Result[1][1] = 2.0f / (Top - Bottom);
        Result[2][2] = -1.0f / (Far - Near);
        Result[3][3] = 1.0f;
        Result[0][3] = -(Right + Left) / (Right - Left);
        Result[1][3] = -(Top + Bottom) / (Top - Bottom);
        Result[2][3] = -Near / (Far - Near);
        return Result;
    }

    /**
     * @brief 视图矩阵(右手系, 列向量约定): 把世界坐标变换到摄像机空间
     * @param Eye 摄像机位置
     * @param Center 注视目标
     * @param Up 世界上方向(不必单位化)
     */
    [[nodiscard]] static Matrix lookAt(Vec3f const& Eye, Vec3f const& Center, Vec3f const& Up) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Vec3f const Forward = (Center - Eye).normalized();
        Vec3f const Side = Vec3f::cross(Forward, Up).normalized(Vec3f(1.0f, 0.0f, 0.0f));
        Vec3f const UpAxis = Vec3f::cross(Side, Forward);

        Matrix Result = identity();
        Result[0][0] = Side.x();
        Result[0][1] = Side.y();
        Result[0][2] = Side.z();
        Result[1][0] = UpAxis.x();
        Result[1][1] = UpAxis.y();
        Result[1][2] = UpAxis.z();
        Result[2][0] = -Forward.x();
        Result[2][1] = -Forward.y();
        Result[2][2] = -Forward.z();
        Result[0][3] = -Side.dot(Eye);
        Result[1][3] = -UpAxis.dot(Eye);
        Result[2][3] = Forward.dot(Eye);
        return Result;
    }

    /**
     * @brief 变换点(仿射, w=1): 含平移
     */
    [[nodiscard]] constexpr Vec3f transformPoint(Vec3f const& Point) const noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Vec4f const Result = *this * Vec4f(Point.x(), Point.y(), Point.z(), 1.0f);
        return Vec3f(Result.x(), Result.y(), Result.z());
    }

    /**
     * @brief 变换方向(w=0): 不含平移
     */
    [[nodiscard]] constexpr Vec3f transformDirection(Vec3f const& Direction) const noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, float>)
    {
        Vec4f const Result = *this * Vec4f(Direction.x(), Direction.y(), Direction.z(), 0.0f);
        return Vec3f(Result.x(), Result.y(), Result.z());
    }

private:
    /**
     * @brief 由已知行列式求逆(伴随矩阵法); 内部辅助
     */
    [[nodiscard]] constexpr Matrix inverseUnchecked(value_type Det) const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4))
    {
        Matrix Result {};
        if constexpr (Rows == 2) {
            Result[0][0] = Elements[1][1] / Det;
            Result[0][1] = -Elements[0][1] / Det;
            Result[1][0] = -Elements[1][0] / Det;
            Result[1][1] = Elements[0][0] / Det;
        }
        else if constexpr (Rows == 3) {
            Result[0][0] = (Elements[1][1] * Elements[2][2] - Elements[1][2] * Elements[2][1]) / Det;
            Result[0][1] = (Elements[0][2] * Elements[2][1] - Elements[0][1] * Elements[2][2]) / Det;
            Result[0][2] = (Elements[0][1] * Elements[1][2] - Elements[0][2] * Elements[1][1]) / Det;
            Result[1][0] = (Elements[1][2] * Elements[2][0] - Elements[1][0] * Elements[2][2]) / Det;
            Result[1][1] = (Elements[0][0] * Elements[2][2] - Elements[0][2] * Elements[2][0]) / Det;
            Result[1][2] = (Elements[0][2] * Elements[1][0] - Elements[0][0] * Elements[1][2]) / Det;
            Result[2][0] = (Elements[1][0] * Elements[2][1] - Elements[1][1] * Elements[2][0]) / Det;
            Result[2][1] = (Elements[0][1] * Elements[2][0] - Elements[0][0] * Elements[2][1]) / Det;
            Result[2][2] = (Elements[0][0] * Elements[1][1] - Elements[0][1] * Elements[1][0]) / Det;
        }
        else {
            // 4x4: 16 个 3x3 余子式
            auto Cofactor = [this](size_t SkipRow, size_t SkipColumn) -> value_type {
                Matrix<Ty, 3, 3> Minor {};
                size_t OutRow = 0;
                for (size_t Row = 0; Row < 4; ++Row) {
                    if (Row == SkipRow) {
                        continue;
                    }
                    size_t OutColumn = 0;
                    for (size_t Column = 0; Column < 4; ++Column) {
                        if (Column == SkipColumn) {
                            continue;
                        }
                        Minor[OutRow][OutColumn++] = Elements[Row][Column];
                    }
                    ++OutRow;
                }
                return Minor.determinant();
            };
            for (size_t Row = 0; Row < 4; ++Row) {
                for (size_t Column = 0; Column < 4; ++Column) {
                    value_type const C = Cofactor(Column, Row); // 转置位置
                    Result[Row][Column] = ((Row + Column) % 2 == 0 ? C : -C) / Det;
                }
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
 * @note 内维循环变量用 K(不遮蔽模板参数 Middle); 4x4 float 运行时走 SIMD 快速路径,
 *       常量求值走标量循环(语义一致, FMA 收缩可能带来末位 ULP 差异)
 */
template <Arithmetic Ty, size_t Rows, size_t Middle, size_t Columns>
[[nodiscard]] constexpr Matrix<Ty, Rows, Columns> multiply(
    Matrix<Ty, Rows, Middle> const& Left,
    Matrix<Ty, Middle, Columns> const& Right) noexcept
{
    Matrix<Ty, Rows, Columns> Result {};
    if constexpr (Rows == 4 && Middle == 4 && Columns == 4 && std::same_as<Ty, float>) {
        if (!std::is_constant_evaluated() && simd::Enabled) {
            simd::multiplyMat4(Left.data(), Right.data(), Result.data());
            return Result;
        }
    }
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
 * @note 4x4 float 运行时走 SIMD 快速路径
 */
template <Arithmetic Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr Vector<Ty, Rows> operator*(
    Matrix<Ty, Rows, Columns> const& Left,
    Vector<Ty, Columns> const& Right) noexcept
{
    Vector<Ty, Rows> Result {};
    if constexpr (Rows == 4 && Columns == 4 && std::same_as<Ty, float>) {
        if (!std::is_constant_evaluated() && simd::Enabled) {
            simd::multiplyMat4Vec4(Left.data(), Right.data(), Result.data());
            return Result;
        }
    }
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

/**
 * @brief 浮点矩阵近似相等(逐元素相对+绝对混合判据, 与标量版一致)
 */
template <std::floating_point Ty, size_t Rows, size_t Columns>
[[nodiscard]] constexpr bool isNearlyEqual(
    Matrix<Ty, Rows, Columns> const& Left,
    Matrix<Ty, Rows, Columns> const& Right,
    Ty Tolerance = static_cast<Ty>(Tiny)) noexcept
{
    for (size_t Row = 0; Row < Rows; ++Row) {
        for (size_t Column = 0; Column < Columns; ++Column) {
            if (!isNearlyEqual(Left[Row][Column], Right[Row][Column], Tolerance)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace infra
