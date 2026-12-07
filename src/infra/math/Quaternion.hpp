#pragma once

#include <cmath>

#include "MathCommon.hpp"
#include "Vector.hpp"

namespace pictor::infra
{

/**
 * @brief 四元数(存储顺序为 (x, y, z, w), 默认构造为单位四元数)
 * @note 旋转等运算要求单位四元数; rotate/fromAxisAngle 内部会归一化以确保正确性
 */
struct Quaternion
{
    Vec4f Data; // (x, y, z, w)

    [[nodiscard]] float x() const noexcept { return Data.x(); }
    [[nodiscard]] float y() const noexcept { return Data.y(); }
    [[nodiscard]] float z() const noexcept { return Data.z(); }
    [[nodiscard]] float w() const noexcept { return Data.w(); }

    constexpr Quaternion() noexcept : Data(0.0f, 0.0f, 0.0f, 1.0f) {}

    constexpr Quaternion(float InX, float InY, float InZ, float InW) noexcept
        : Data(InX, InY, InZ, InW)
    {
    }

    /**
     * @brief 从轴角构造单位四元数
     * @param Axis 旋转轴; 内部会归一化
     * @param Radians 旋转角(弧度)
     * @return 表示绕 Axis 旋转 Radians 的单位四元数
     */
    static Quaternion fromAxisAngle(Vec3f const& Axis, float Radians) noexcept
    {
        Vec3f const NormalizedAxis = Axis.normalized();
        float const HalfAngle = Radians * 0.5f;
        float const SinHalf = std::sin(HalfAngle);
        return Quaternion(
            NormalizedAxis.x() * SinHalf,
            NormalizedAxis.y() * SinHalf,
            NormalizedAxis.z() * SinHalf,
            std::cos(HalfAngle));
    }

    /**
     * @brief 四元数乘法(汉密尔顿积)
     * @param Other 右操作数
     */
    [[nodiscard]] Quaternion operator*(Quaternion const& Other) const noexcept
    {
        return Quaternion(
            w() * Other.x() + x() * Other.w() + y() * Other.z() - z() * Other.y(),
            w() * Other.y() - x() * Other.z() + y() * Other.w() + z() * Other.x(),
            w() * Other.z() + x() * Other.y() - y() * Other.x() + z() * Other.w(),
            w() * Other.w() - x() * Other.x() - y() * Other.y() - z() * Other.z());
    }

    /**
     * @brief 共轭(对单位四元数等价于逆, 表示相反的旋转)
     */
    [[nodiscard]] Quaternion conjugate() const noexcept
    {
        return Quaternion(-x(), -y(), -z(), w());
    }

    /**
     * @brief 旋转向量: v' = q * v * q^{-1}
     * @param Value 待旋转向量
     * @return 旋转后的向量
     * @note 内部先归一化四元数, 保证非单位四元数下结果亦正确
     */
    [[nodiscard]] Vec3f rotate(Vec3f const& Value) const noexcept
    {
        Quaternion const Unit = normalized();
        Quaternion const Pure(Value.x(), Value.y(), Value.z(), 0.0f);
        Quaternion const Result = Unit * Pure * Unit.conjugate();
        return Vec3f(Result.x(), Result.y(), Result.z());
    }

    /**
     * @brief 模的平方
     */
    [[nodiscard]] float lengthSquared() const noexcept
    {
        return w() * w() + x() * x() + y() * y() + z() * z();
    }

    /**
     * @brief 原地归一化
     * @return *this; 退化(模过小)时保持原值
     */
    Quaternion& normalize() noexcept
    {
        float const Length = std::sqrt(lengthSquared());
        if (Length > Tiny) {
            Data = Vec4f(x() / Length, y() / Length, z() / Length, w() / Length);
        }
        return *this;
    }

    /**
     * @brief 返回归一化副本
     * @return 单位四元数; 退化(模过小)时返回单位四元数(identity)
     */
    [[nodiscard]] Quaternion normalized() const noexcept
    {
        float const Length = std::sqrt(lengthSquared());
        if (Length <= Tiny) {
            return Quaternion {};
        }
        return Quaternion(x() / Length, y() / Length, z() / Length, w() / Length);
    }

    /**
     * @brief 四元数点积
     * @param Other 另一四元数
     */
    [[nodiscard]] float dot(Quaternion const& Other) const noexcept
    {
        return w() * Other.w() + x() * Other.x() + y() * Other.y() + z() * Other.z();
    }

    /**
     * @brief 球面线性插值
     * @param A 起始四元数(单位)
     * @param B 终止四元数(单位)
     * @param T 插值因子, 有效范围 [0, 1]
     * @return 单位四元数
     * @note 内部处理最短弧方向并对结果归一化
     */
    static Quaternion slerp(Quaternion const& A, Quaternion const& B, float T) noexcept
    {
        float CosOmega = std::clamp(A.dot(B), -1.0f, 1.0f);
        Quaternion End = B;
        if (CosOmega < 0.0f) {
            End = Quaternion(-B.x(), -B.y(), -B.z(), -B.w());
            CosOmega = -CosOmega;
        }

        float K0;
        float K1;
        if (CosOmega > 0.9995f) {
            // 角度过小退化为线性插值, 结果仍需归一化
            K0 = 1.0f - T;
            K1 = T;
        } else {
            float const SinOmega = std::sqrt(1.0f - CosOmega * CosOmega);
            float const Omega = std::atan2(SinOmega, CosOmega);
            float const InvSin = 1.0f / SinOmega;
            K0 = std::sin((1.0f - T) * Omega) * InvSin;
            K1 = std::sin(T * Omega) * InvSin;
        }

        return Quaternion(
            K0 * A.x() + K1 * End.x(),
            K0 * A.y() + K1 * End.y(),
            K0 * A.z() + K1 * End.z(),
            K0 * A.w() + K1 * End.w()).normalized();
    }
};

} // namespace pictor::infra
