#pragma once

//
// Quaternion.hpp — 四元数旋转
//
// 约定:
//   * 存储顺序 (x, y, z, w), 默认构造为单位四元数(identity);
//   * 旋转 v' = q * v * q^-1, 与 Matrix 的列向量约定一致(q.toMatrix() * v == q.rotate(v));
//   * rotate() 为快速路径, 前置条件 |q| = 1(不内部归一化); 需要容忍非单位
//     输入时请用 rotateSafe();
//   * slerp/nlerp 输出恒为单位四元数; lerp 输出需要调用方自行归一化。
//

#include <algorithm>
#include <cmath>

#include "MathCommon.hpp"
#include "Matrix.hpp"
#include "Vector.hpp"

namespace infra
{

struct Quaternion
{
    Vec4f Data; // (x, y, z, w)

    [[nodiscard]] constexpr float x() const noexcept { return Data.x(); }
    [[nodiscard]] constexpr float y() const noexcept { return Data.y(); }
    [[nodiscard]] constexpr float z() const noexcept { return Data.z(); }
    [[nodiscard]] constexpr float w() const noexcept { return Data.w(); }

    constexpr Quaternion() noexcept : Data(0.0f, 0.0f, 0.0f, 1.0f) {}

    constexpr Quaternion(float InX, float InY, float InZ, float InW) noexcept
        : Data(InX, InY, InZ, InW)
    {
    }

    /**
     * @brief 从向量部分 + 标量部分构造
     */
    constexpr Quaternion(Vec3f const& Vector, float Scalar) noexcept
        : Data(Vector.x(), Vector.y(), Vector.z(), Scalar)
    {
    }

    /**
     * @brief 从轴角构造单位四元数
     * @param Axis 旋转轴; 内部会归一化
     * @param Radians 旋转角(弧度)
     * @return 表示绕 Axis 旋转 Radians 的单位四元数; 轴退化(近零)时返回 identity
     * @note 因依赖 std::sin/cos(部分标准库实现不支持常量求值), 本函数非 constexpr
     */
    static Quaternion fromAxisAngle(Vec3f const& Axis, float Radians) noexcept
    {
        Vec3f const NormalizedAxis = Axis.normalized();
        if (NormalizedAxis.lengthSquared() <= EpsilonSquared) {
            return Quaternion {}; // 零轴: 无旋转(修复: 旧实现会产出非单位四元数)
        }
        float const HalfAngle = Radians * 0.5f;
        float const SinHalf = std::sin(HalfAngle);
        return Quaternion(
            NormalizedAxis.x() * SinHalf,
            NormalizedAxis.y() * SinHalf,
            NormalizedAxis.z() * SinHalf,
            std::cos(HalfAngle));
    }

    /**
     * @brief 从旋转矩阵构造单位四元数(Shepperd 方法; 矩阵应为纯旋转/正交)
     * @param Matrix3 3x3 旋转矩阵
     */
    static Quaternion fromMatrix(Mat3f const& Matrix3) noexcept
    {
        float const Trace = Matrix3[0][0] + Matrix3[1][1] + Matrix3[2][2];
        Quaternion Result;
        if (Trace > 0.0f) {
            float const S = std::sqrt(Trace + 1.0f) * 2.0f;
            Result = Quaternion(
                (Matrix3[2][1] - Matrix3[1][2]) / S,
                (Matrix3[0][2] - Matrix3[2][0]) / S,
                (Matrix3[1][0] - Matrix3[0][1]) / S,
                0.25f * S);
        }
        else if (Matrix3[0][0] > Matrix3[1][1] && Matrix3[0][0] > Matrix3[2][2]) {
            float const S = std::sqrt(1.0f + Matrix3[0][0] - Matrix3[1][1] - Matrix3[2][2]) * 2.0f;
            Result = Quaternion(
                0.25f * S,
                (Matrix3[0][1] + Matrix3[1][0]) / S,
                (Matrix3[0][2] + Matrix3[2][0]) / S,
                (Matrix3[2][1] - Matrix3[1][2]) / S);
        }
        else if (Matrix3[1][1] > Matrix3[2][2]) {
            float const S = std::sqrt(1.0f + Matrix3[1][1] - Matrix3[0][0] - Matrix3[2][2]) * 2.0f;
            Result = Quaternion(
                (Matrix3[0][1] + Matrix3[1][0]) / S,
                0.25f * S,
                (Matrix3[1][2] + Matrix3[2][1]) / S,
                (Matrix3[0][2] - Matrix3[2][0]) / S);
        }
        else {
            float const S = std::sqrt(1.0f + Matrix3[2][2] - Matrix3[0][0] - Matrix3[1][1]) * 2.0f;
            Result = Quaternion(
                (Matrix3[0][2] + Matrix3[2][0]) / S,
                (Matrix3[1][2] + Matrix3[2][1]) / S,
                0.25f * S,
                (Matrix3[1][0] - Matrix3[0][1]) / S);
        }
        Result.normalize();
        return Result;
    }

    /**
     * @brief 从欧拉角构造(顺序: 先绕 Z 转 Roll, 再绕 Y 转 Yaw, 最后绕 X 转 Pitch;
     *       即 R = Rx(Pitch) * Ry(Yaw) * Rz(Roll), 应用于列向量)
     */
    static Quaternion fromEulerRadians(float Pitch, float Yaw, float Roll) noexcept
    {
        float const HalfPitch = Pitch * 0.5f;
        float const HalfYaw = Yaw * 0.5f;
        float const HalfRoll = Roll * 0.5f;
        float const Cp = std::cos(HalfPitch);
        float const Sp = std::sin(HalfPitch);
        float const Cy = std::cos(HalfYaw);
        float const Sy = std::sin(HalfYaw);
        float const Cr = std::cos(HalfRoll);
        float const Sr = std::sin(HalfRoll);
        return Quaternion(
            Sp * Cy * Cr - Cp * Sy * Sr,
            Cp * Sy * Cr + Sp * Cy * Sr,
            Cp * Cy * Sr - Sp * Sy * Cr,
            Cp * Cy * Cr + Sp * Sy * Sr);
    }

    /**
     * @brief 从欧拉角(角度制)构造, 顺序与 fromEulerRadians 一致
     */
    static Quaternion fromEulerDegrees(float Pitch, float Yaw, float Roll) noexcept
    {
        return fromEulerRadians(degreesToRadians(Pitch), degreesToRadians(Yaw), degreesToRadians(Roll));
    }

    /**
     * @brief 从方向向量构造朝向(lookRotation): 使 -Z 轴指向 Direction
     * @param Direction 目标方向(不必单位化); 近零时返回 identity
     * @param Up 参考上方向(与 Direction 平行时自动选正交轴)
     */
    static Quaternion fromDirection(Vec3f const& Direction, Vec3f const& Up = Vec3f(0.0f, 1.0f, 0.0f)) noexcept
    {
        Vec3f const Forward = Direction.normalized();
        if (Forward.lengthSquared() <= EpsilonSquared) {
            return Quaternion {};
        }
        // 右手系: Side = Forward × Up, 保证基为正交旋转(行列式 +1)
        Vec3f Side = Vec3f::cross(Forward, Up);
        if (Side.lengthSquared() <= EpsilonSquared) {
            Vec3f const Alternate = std::abs(Up.y()) < 0.9f ? Vec3f(0.0f, 1.0f, 0.0f) : Vec3f(1.0f, 0.0f, 0.0f);
            Side = Vec3f::cross(Forward, Alternate);
        }
        Side.normalize();
        Vec3f const UpAxis = Vec3f::cross(Side, Forward);
        Mat3f Basis {};
        Basis[0] = {Side.x(), UpAxis.x(), -Forward.x()};
        Basis[1] = {Side.y(), UpAxis.y(), -Forward.y()};
        Basis[2] = {Side.z(), UpAxis.z(), -Forward.z()};
        return fromMatrix(Basis);
    }

    /**
     * @brief 从 From 到 To 的最短弧旋转(炮塔瞄准等场景)
     * @param From 起始方向(不必单位化)
     * @param To 目标方向(不必单位化)
     * @return 使 To = q * From 的单位四元数; 反向时绕任一正交轴转 π
     */
    static Quaternion fromVectors(Vec3f const& From, Vec3f const& To) noexcept
    {
        Vec3f const A = From.normalized();
        Vec3f const B = To.normalized();
        if (A.lengthSquared() <= EpsilonSquared || B.lengthSquared() <= EpsilonSquared) {
            return Quaternion {};
        }
        float const Dot = std::clamp(A.dot(B), -1.0f, 1.0f);
        if (Dot > 1.0f - Epsilon) {
            return Quaternion {};
        }
        if (Dot < -1.0f + Epsilon) {
            // 180°: 绕任一与 A 正交的轴
            Vec3f Axis = Vec3f::cross(A, Vec3f(1.0f, 0.0f, 0.0f));
            if (Axis.lengthSquared() <= EpsilonSquared) {
                Axis = Vec3f::cross(A, Vec3f(0.0f, 1.0f, 0.0f));
            }
            return fromAxisAngle(Axis.normalized(), Pi);
        }
        Vec3f const Axis = Vec3f::cross(A, B);
        float const Angle = std::atan2(Axis.length(), Dot);
        return fromAxisAngle(Axis, Angle);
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
     * @brief 标量乘(物理积分用: q + 0.5*dt*(ω⊗q))
     */
    [[nodiscard]] Quaternion operator*(float Scalar) const noexcept
    {
        return Quaternion(x() * Scalar, y() * Scalar, z() * Scalar, w() * Scalar);
    }

    [[nodiscard]] friend Quaternion operator*(float Scalar, Quaternion const& Q) noexcept
    {
        return Q * Scalar;
    }

    /**
     * @brief 逐分量加(物理积分用; 结果通常需要归一化)
     */
    [[nodiscard]] Quaternion operator+(Quaternion const& Other) const noexcept
    {
        return Quaternion(x() + Other.x(), y() + Other.y(), z() + Other.z(), w() + Other.w());
    }

    /**
     * @brief 逐分量减
     */
    [[nodiscard]] Quaternion operator-(Quaternion const& Other) const noexcept
    {
        return Quaternion(x() - Other.x(), y() - Other.y(), z() - Other.z(), w() - Other.w());
    }

    Quaternion& operator+=(Quaternion const& Other) noexcept
    {
        Data += Other.Data;
        return *this;
    }

    Quaternion& operator-=(Quaternion const& Other) noexcept
    {
        Data -= Other.Data;
        return *this;
    }

    Quaternion& operator*=(float Scalar) noexcept
    {
        Data *= Scalar;
        return *this;
    }

    Quaternion& operator/=(float Scalar) noexcept
    {
        Data /= Scalar;
        return *this;
    }

    /**
     * @brief 共轭(对单位四元数等价于逆, 表示相反的旋转)
     */
    [[nodiscard]] Quaternion conjugate() const noexcept
    {
        return Quaternion(-x(), -y(), -z(), w());
    }

    /**
     * @brief 逆(q^-1 = q* / |q|^2, 非单位四元数亦正确)
     */
    [[nodiscard]] Quaternion inverse() const noexcept
    {
        float const LengthSquared = this->lengthSquared();
        if (LengthSquared <= EpsilonSquared) {
            return Quaternion {};
        }
        return Quaternion(-x() / LengthSquared, -y() / LengthSquared, -z() / LengthSquared,
                          w() / LengthSquared);
    }

    /**
     * @brief 旋转向量(快速路径): v' = q * v * q^-1 的叉积展开, 21 次乘法
     * @param Value 待旋转向量
     * @return 旋转后的向量
     * @note 前置条件: *this 必须是单位四元数(内部不归一化);
     *       无法保证单位时请用 rotateSafe()
     */
    [[nodiscard]] Vec3f rotate(Vec3f const& Value) const noexcept
    {
        Vec3f const Qv(x(), y(), z());
        Vec3f const T = 2.0f * Vec3f::cross(Qv, Value);
        return Value + w() * T + Vec3f::cross(Qv, T);
    }

    /**
     * @brief 旋转向量(安全路径): 内部先归一化, 非单位四元数下结果亦正确
     * @note 每次调用含一次 sqrt; 热路径请保证单位后改用 rotate()
     */
    [[nodiscard]] Vec3f rotateSafe(Vec3f const& Value) const noexcept
    {
        Quaternion const Unit = normalized();
        Vec3f const Qv(Unit.x(), Unit.y(), Unit.z());
        Vec3f const T = 2.0f * Vec3f::cross(Qv, Value);
        return Value + Unit.w() * T + Vec3f::cross(Qv, T);
    }

    /**
     * @brief 模的平方
     */
    [[nodiscard]] float lengthSquared() const noexcept
    {
        return Data.lengthSquared();
    }

    /**
     * @brief 模
     */
    [[nodiscard]] float length() const noexcept
    {
        return std::sqrt(lengthSquared());
    }

    /**
     * @brief 原地归一化
     * @return *this; 退化(模过小)时保持原值
     */
    Quaternion& normalize() noexcept
    {
        float const LengthSquared = this->lengthSquared();
        if (LengthSquared > EpsilonSquared) {
            Data *= 1.0f / std::sqrt(LengthSquared);
        }
        return *this;
    }

    /**
     * @brief 返回归一化副本
     * @return 单位四元数; 退化(模过小)时返回单位四元数(identity)
     */
    [[nodiscard]] Quaternion normalized() const noexcept
    {
        float const LengthSquared = this->lengthSquared();
        if (LengthSquared <= EpsilonSquared) {
            return Quaternion {};
        }
        return *this * (1.0f / std::sqrt(LengthSquared));
    }

    /**
     * @brief 四元数点积
     * @param Other 另一四元数
     */
    [[nodiscard]] float dot(Quaternion const& Other) const noexcept
    {
        return Data.dot(Other.Data);
    }

    /**
     * @brief 转换为 3x3 旋转矩阵(等价于 rotate 的矩阵形式)
     */
    [[nodiscard]] Mat3f toMatrix() const noexcept
    {
        float const X2 = x() + x();
        float const Y2 = y() + y();
        float const Z2 = z() + z();
        float const XX = x() * X2;
        float const XY = x() * Y2;
        float const XZ = x() * Z2;
        float const YY = y() * Y2;
        float const YZ = y() * Z2;
        float const ZZ = z() * Z2;
        float const WX = w() * X2;
        float const WY = w() * Y2;
        float const WZ = w() * Z2;
        Mat3f Result {};
        Result[0] = {1.0f - (YY + ZZ), XY - WZ, XZ + WY};
        Result[1] = {XY + WZ, 1.0f - (XX + ZZ), YZ - WX};
        Result[2] = {XZ - WY, YZ + WX, 1.0f - (XX + YY)};
        return Result;
    }

    /**
     * @brief 转换为 4x4 旋转矩阵(无平移)
     */
    [[nodiscard]] Mat4f toMatrix4() const noexcept
    {
        Mat3f const Rotation = toMatrix();
        Mat4f Result = Mat4f::identity();
        for (size_t Row = 0; Row < 3; ++Row) {
            for (size_t Column = 0; Column < 3; ++Column) {
                Result[Row][Column] = Rotation[Row][Column];
            }
        }
        return Result;
    }

    /**
     * @brief 提取轴角表示
     * @param Axis 输出旋转轴(单位向量; 恒等旋转时为 (1,0,0))
     * @param Radians 输出旋转角(弧度, [0, π])
     */
    void toAxisAngle(Vec3f& Axis, float& Radians) const noexcept
    {
        Quaternion const Unit = normalized();
        float const CosHalf = std::clamp(Unit.w(), -1.0f, 1.0f);
        Radians = 2.0f * std::acos(CosHalf);
        float const SinHalf = std::sqrt(std::max(0.0f, 1.0f - CosHalf * CosHalf));
        if (SinHalf <= Epsilon) {
            Axis = Vec3f(1.0f, 0.0f, 0.0f);
        }
        else {
            Axis = Vec3f(Unit.x(), Unit.y(), Unit.z()) / SinHalf;
        }
    }

    /**
     * @brief 指数映射: 从旋转向量(轴 * 角)构造单位四元数
     * @param RotationVector 轴角向量(模 = 旋转角弧度)
     * @note 与 log 互逆; 用于角速度积分 q(t+dt) = exp(ω·dt/2) * q(t)
     */
    static Quaternion exp(Vec3f const& RotationVector) noexcept
    {
        float const Angle = RotationVector.length();
        if (Angle <= Epsilon) {
            // 小角: 一阶近似, 保持单位
            Quaternion const Linear(RotationVector.x() * 0.5f, RotationVector.y() * 0.5f,
                                    RotationVector.z() * 0.5f, 1.0f);
            return Linear.normalized();
        }
        Vec3f const Axis = RotationVector / Angle;
        float const HalfAngle = Angle * 0.5f;
        return Quaternion(Axis * std::sin(HalfAngle), std::cos(HalfAngle));
    }

    /**
     * @brief 对数映射: 返回旋转向量(轴 * 角, 模 = 旋转角弧度)
     * @note 恒等旋转返回零向量; 与 exp 互逆
     */
    [[nodiscard]] Vec3f log() const noexcept
    {
        Quaternion const Unit = normalized();
        float const CosHalf = std::clamp(Unit.w(), -1.0f, 1.0f);
        float const HalfAngle = std::acos(CosHalf);
        float const SinHalf = std::sin(HalfAngle);
        if (std::abs(SinHalf) <= Epsilon) {
            return Vec3f {};
        }
        return Vec3f(Unit.x(), Unit.y(), Unit.z()) * (2.0f * HalfAngle / SinHalf);
    }

    /**
     * @brief 两四元数间的最短角(弧度, [0, π])
     */
    [[nodiscard]] float angleBetween(Quaternion const& Other) const noexcept
    {
        return 2.0f * std::acos(std::clamp(std::abs(dot(Other)), 0.0f, 1.0f));
    }

    /**
     * @brief 线性插值(不归一化, 快; 结果通常需 normalize)
     * @note 插值路径不是等角速度; 需要等角速度请用 slerp
     */
    [[nodiscard]] static Quaternion lerp(Quaternion const& A, Quaternion const& B, float T) noexcept
    {
        return Quaternion(
            std::lerp(A.x(), B.x(), T),
            std::lerp(A.y(), B.y(), T),
            std::lerp(A.z(), B.z(), T),
            std::lerp(A.w(), B.w(), T)).normalized();
    }

    /**
     * @brief 归一化线性插值: 处理最短弧, 输出单位四元数; 速度远快于 slerp,
     *        旋转幅度较小时视觉差异可忽略(动画/蒙皮常用)
     */
    [[nodiscard]] static Quaternion nlerp(Quaternion const& A, Quaternion const& B, float T) noexcept
    {
        Quaternion End = B;
        if (A.dot(B) < 0.0f) {
            End = B * -1.0f;
        }
        return lerp(A, End, T);
    }

    /**
     * @brief 球面线性插值(等角速度)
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
        }
        else {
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

    /**
     * @brief 精确相等比较(浮点; 近似比较请用 isNearlyEqual)
     */
    [[nodiscard]] bool operator==(Quaternion const& Other) const noexcept = default;
};

/**
 * @brief 四元数近似相等(逐分量相对+绝对混合判据)
 */
[[nodiscard]] inline bool isNearlyEqual(
    Quaternion const& Left,
    Quaternion const& Right,
    float Tolerance = Tiny) noexcept
{
    return isNearlyEqual(Left.Data, Right.Data, Tolerance);
}

} // namespace infra
