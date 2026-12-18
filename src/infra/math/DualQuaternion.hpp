#pragma once

//
// DualQuaternion.hpp — 双四元数(刚性变换的 8 分量表示)
//
// 用途: 蒙皮(双四元数混合 DLB)、刚体插值。相对 4x4 矩阵:
//   * 存储减半, 变换点/方向运算约减半;
//   * 混合(nlerp)天然保持刚体性质, 不塌缩(线性矩阵混合会塌缩成缩放)。
//
// 表示: Real = 旋转四元数, Dual = 0.5 * t ⊗ Real(t 为平移的纯四元数)。
//

#include "Quaternion.hpp"
#include "Transform.hpp"

namespace infra
{

struct DualQuaternion
{
    Quaternion Real {};
    Quaternion Dual {0.0f, 0.0f, 0.0f, 0.0f};

    constexpr DualQuaternion() noexcept = default;

    constexpr DualQuaternion(Quaternion const& InReal, Quaternion const& InDual) noexcept
        : Real(InReal), Dual(InDual)
    {
    }

    /**
     * @brief 恒等变换
     */
    [[nodiscard]] static constexpr DualQuaternion identity() noexcept
    {
        return DualQuaternion {};
    }

    /**
     * @brief 由旋转 + 平移构造
     */
    [[nodiscard]] static DualQuaternion fromRotationTranslation(
        Quaternion const& Rotation,
        Vec3f const& Translation) noexcept
    {
        return DualQuaternion(Rotation, Quaternion(Translation, 0.0f) * Rotation * 0.5f);
    }

    /**
     * @brief 由 Transform 构造
     * @note 非均匀缩放无法表示, 仅使用 Position 与 Rotation
     */
    [[nodiscard]] static DualQuaternion fromTransform(Transform const& TransformIn) noexcept
    {
        return fromRotationTranslation(TransformIn.Rotation, TransformIn.Position);
    }

    /**
     * @brief 归一化(Real 单位化, Dual 同步缩放)
     */
    void normalize() noexcept
    {
        float const Length = Real.length();
        if (Length > Epsilon) {
            Real = Real * (1.0f / Length);
            Dual = Dual * (1.0f / Length);
        }
    }

    /**
     * @brief 归一化副本
     */
    [[nodiscard]] DualQuaternion normalized() const noexcept
    {
        float const Length = Real.length();
        if (Length <= Epsilon) {
            return DualQuaternion {};
        }
        float const InverseLength = 1.0f / Length;
        return DualQuaternion(Real * InverseLength, Dual * InverseLength);
    }

    /**
     * @brief 合成: 先应用 Other, 再应用 *this
     */
    [[nodiscard]] DualQuaternion operator*(DualQuaternion const& Other) const noexcept
    {
        return DualQuaternion(Real * Other.Real, Real * Other.Dual + Dual * Other.Real);
    }

    /**
     * @brief 变换点: p' = q p q* + 2 d q*
     */
    [[nodiscard]] Vec3f transformPoint(Vec3f const& Point) const noexcept
    {
        Vec3f const RealVector(Real.x(), Real.y(), Real.z());
        Vec3f const DualVector(Dual.x(), Dual.y(), Dual.z());
        Vec3f const T = 2.0f * Vec3f::cross(RealVector, Point);
        Vec3f const Rotated = Point + Real.w() * T + Vec3f::cross(RealVector, T);
        // 2 d q* 的向量部分
        Vec3f const Dq = 2.0f * (DualVector * Real.w() - Vec3f::cross(DualVector, RealVector)
                                 - RealVector * Dual.w());
        return Rotated + Dq;
    }

    /**
     * @brief 变换方向(忽略平移部分)
     */
    [[nodiscard]] Vec3f transformDirection(Vec3f const& Direction) const noexcept
    {
        return Real.rotate(Direction);
    }

    /**
     * @brief 转换为 4x4 矩阵
     */
    [[nodiscard]] Mat4f toMatrix() const noexcept
    {
        Mat3f const RotationMatrix = Real.toMatrix();
        Mat4f Result {};
        for (size_t Row = 0; Row < 3; ++Row) {
            for (size_t Column = 0; Column < 3; ++Column) {
                Result[Row][Column] = RotationMatrix[Row][Column];
            }
        }
        Vec3f const Translation = transformPoint(Vec3f {});
        Result[0][3] = Translation.x();
        Result[1][3] = Translation.y();
        Result[2][3] = Translation.z();
        Result[3][3] = 1.0f;
        return Result;
    }

    /**
     * @brief 双四元数线性混合(蒙皮 DLB 的核心; 处理最短弧)
     * @param A 起始
     * @param B 终止
     * @param T 混合因子
     */
    [[nodiscard]] static DualQuaternion nlerp(DualQuaternion const& A, DualQuaternion const& B, float T) noexcept
    {
        DualQuaternion End = B;
        if (A.Real.dot(B.Real) < 0.0f) {
            End = DualQuaternion(B.Real * -1.0f, B.Dual * -1.0f);
        }
        return DualQuaternion(
            Quaternion::nlerp(A.Real, End.Real, T),
            A.Dual * (1.0f - T) + End.Dual * T).normalized();
    }

    /**
     * @brief 与 Transform 互转
     */
    [[nodiscard]] Transform toTransform() const noexcept
    {
        Transform Result;
        Result.Rotation = Real;
        Result.Position = transformPoint(Vec3f {});
        Result.Scale = Vec3f(1.0f, 1.0f, 1.0f);
        return Result;
    }
};

} // namespace infra
