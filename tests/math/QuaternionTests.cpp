// QuaternionTests.cpp — 四元数构造/旋转/矩阵互转/插值/指数对数/退化回归。

#include "TestFramework.h"

#include <infra/math/Quaternion.hpp>
#include <infra/math/Transform.hpp>

#include <cmath>
#include <random>

using namespace infra;

PICTOR_TEST_CASE(Quaternion_IdentityAndConjugate)
{
    Quaternion const Identity;
    PICTOR_CHECK_EQ(Identity.w(), 1.0f);
    PICTOR_CHECK(Identity.rotate(Vec3f(1.0f, 2.0f, 3.0f)) == Vec3f(1.0f, 2.0f, 3.0f));
    PICTOR_CHECK((Identity * Quaternion(1.0f, 2.0f, 3.0f, 4.0f)) == Quaternion(1.0f, 2.0f, 3.0f, 4.0f));
}

PICTOR_TEST_CASE(Quaternion_AxisAngleRegression)
{
    // 回归: 零轴必须返回 identity(旧实现产出非单位四元数)
    Quaternion const Degenerate = Quaternion::fromAxisAngle(Vec3f {}, 1.0f);
    PICTOR_CHECK(isNearlyEqual(Degenerate, Quaternion {}, 1e-6f));
    PICTOR_CHECK_NEAR(Degenerate.length(), 1.0f, 1e-6f);

    // 绕 Z 转 90°: (1,0,0) -> (0,1,0)
    Quaternion const Qz = Quaternion::fromAxisAngle(Vec3f(0.0f, 0.0f, 1.0f), HalfPi);
    PICTOR_CHECK(isNearlyEqual(Qz.rotate(Vec3f(1.0f, 0.0f, 0.0f)), Vec3f(0.0f, 1.0f, 0.0f), 1e-6f));

    // 非单位轴自动归一化
    Quaternion const Qy = Quaternion::fromAxisAngle(Vec3f(0.0f, 3.0f, 0.0f), HalfPi);
    PICTOR_CHECK(isNearlyEqual(Qy.rotate(Vec3f(0.0f, 0.0f, 1.0f)), Vec3f(1.0f, 0.0f, 0.0f), 1e-6f));
}

PICTOR_TEST_CASE(Quaternion_RotationComposition)
{
    Quaternion const Qx = Quaternion::fromAxisAngle(Vec3f(1.0f, 0.0f, 0.0f), HalfPi);
    Quaternion const Qy = Quaternion::fromAxisAngle(Vec3f(0.0f, 1.0f, 0.0f), HalfPi);
    Vec3f const Point(1.0f, 0.0f, 0.0f);
    // 先绕 Y 再绕 X == 四元数乘法 Qx * Qy
    Vec3f const Expected = Qx.rotate(Qy.rotate(Point));
    Vec3f const Combined = (Qx * Qy).rotate(Point);
    PICTOR_CHECK(isNearlyEqual(Combined, Expected, 1e-6f));
}

PICTOR_TEST_CASE(Quaternion_RotateVsRotateSafe)
{
    // 非单位四元数: 快速路径按纯数学展开(不做归一化), 安全路径结果正确
    Quaternion const NonUnit(2.0f, 4.0f, 8.0f, 16.0f);
    Vec3f const Point(1.0f, -2.0f, 3.0f);
    Vec3f const Safe = NonUnit.rotateSafe(Point);
    PICTOR_CHECK(isNearlyEqual(Safe.normalized(), (NonUnit.normalized().rotateSafe(Point)).normalized(), 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Safe, NonUnit.normalized().rotate(Point), 1e-5f));
}

PICTOR_TEST_CASE(Quaternion_MatrixRoundTrip)
{
    std::mt19937 Rng(42u);
    std::uniform_real_distribution<float> AxisDistribution(-1.0f, 1.0f);
    std::uniform_real_distribution<float> AngleDistribution(-Pi, Pi);
    for (int Trial = 0; Trial < 64; ++Trial) {
        Vec3f Axis(AxisDistribution(Rng), AxisDistribution(Rng), AxisDistribution(Rng));
        if (Axis.lengthSquared() < 0.01f) {
            continue;
        }
        Quaternion const Q = Quaternion::fromAxisAngle(Axis.normalized(), AngleDistribution(Rng));
        Quaternion const Recovered = Quaternion::fromMatrix(Q.toMatrix());
        // q 与 -q 表示同一旋转: 比较二者中更接近者
        bool const Close = isNearlyEqual(Recovered, Q, 1e-4f) || isNearlyEqual(Recovered, Q * -1.0f, 1e-4f);
        PICTOR_CHECK(Close);
        // 正交性
        Mat3f const M = Q.toMatrix();
        PICTOR_CHECK(isNearlyEqual(multiply(M, M.transpose()), Mat3f::identity(), 1e-5f));
        PICTOR_CHECK_NEAR(M.determinant(), 1.0f, 1e-5f);
    }
}

PICTOR_TEST_CASE(Quaternion_EulerAndAxisAngleExtraction)
{
    Quaternion const Q = Quaternion::fromEulerDegrees(30.0f, 45.0f, 0.0f);
    Vec3f Axis;
    float Angle = 0.0f;
    Q.toAxisAngle(Axis, Angle);
    PICTOR_CHECK_NEAR(Axis.length(), 1.0f, 1e-5f);
    // 恢复的旋转应一致
    Quaternion const Reconstructed = Quaternion::fromAxisAngle(Axis, Angle);
    PICTOR_CHECK(isNearlyEqual(Reconstructed, Q, 1e-5f) || isNearlyEqual(Reconstructed, Q * -1.0f, 1e-5f));

    // 恒等旋转的轴角退化处理
    Vec3f IdentityAxis(9.0f, 9.0f, 9.0f);
    float IdentityAngle = 9.0f;
    Quaternion {}.toAxisAngle(IdentityAxis, IdentityAngle);
    PICTOR_CHECK_NEAR(IdentityAngle, 0.0f, 1e-5f);
    PICTOR_CHECK_NEAR(IdentityAxis.length(), 1.0f, 1e-5f);
}

PICTOR_TEST_CASE(Quaternion_FromDirectionAndVectors)
{
    // 朝向 -Z: 与 lookAt 一致
    Quaternion const Forward = Quaternion::fromDirection(Vec3f(0.0f, 0.0f, -1.0f));
    PICTOR_CHECK(isNearlyEqual(Forward, Quaternion {}, 1e-5f));

    // 朝向 +X: 局部 -Z 旋转到世界 +X
    Quaternion const FacingX = Quaternion::fromDirection(Vec3f(1.0f, 0.0f, 0.0f));
    PICTOR_CHECK(isNearlyEqual(FacingX.rotate(Vec3f(0.0f, 0.0f, -1.0f)), Vec3f(1.0f, 0.0f, 0.0f), 1e-5f));

    // 平行 Up 的退化: 自动选正交轴
    Quaternion const FacingUp = Quaternion::fromDirection(Vec3f(0.0f, 1.0f, 0.0f), Vec3f(0.0f, 1.0f, 0.0f));
    PICTOR_CHECK(isNearlyEqual(FacingUp.rotate(Vec3f(0.0f, 0.0f, -1.0f)), Vec3f(0.0f, 1.0f, 0.0f), 1e-5f));

    // 从 A 到 B
    Quaternion const AB = Quaternion::fromVectors(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(0.0f, 1.0f, 0.0f));
    PICTOR_CHECK(isNearlyEqual(AB.rotate(Vec3f(1.0f, 0.0f, 0.0f)), Vec3f(0.0f, 1.0f, 0.0f), 1e-5f));
    // 同向 → identity
    PICTOR_CHECK(isNearlyEqual(Quaternion::fromVectors(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(2.0f, 0.0f, 0.0f)),
                               Quaternion {}, 1e-5f));
    // 反向 → 180°
    Quaternion const Opposite = Quaternion::fromVectors(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(-1.0f, 0.0f, 0.0f));
    PICTOR_CHECK(isNearlyEqual(Opposite.rotate(Vec3f(1.0f, 0.0f, 0.0f)), Vec3f(-1.0f, 0.0f, 0.0f), 1e-5f));
    PICTOR_CHECK_NEAR(Opposite.length(), 1.0f, 1e-5f);
}

PICTOR_TEST_CASE(Quaternion_Inverse)
{
    Quaternion const Q(1.0f, 2.0f, 3.0f, 4.0f);
    Quaternion const Product = Q * Q.inverse();
    PICTOR_CHECK(isNearlyEqual(Product, Quaternion {}, 1e-5f));
    // 共轭 == 逆(单位四元数)
    Quaternion const Unit = Q.normalized();
    PICTOR_CHECK(isNearlyEqual(Unit.conjugate(), Unit.inverse(), 1e-6f));
    // 退化: 零四元数的逆
    PICTOR_CHECK(isNearlyEqual(Quaternion(0.0f, 0.0f, 0.0f, 0.0f).inverse(), Quaternion {}, 1e-6f));
}

PICTOR_TEST_CASE(Quaternion_SlerpNlerp)
{
    Quaternion const A = Quaternion::fromAxisAngle(Vec3f(1.0f, 0.0f, 0.0f), 0.0f);
    Quaternion const B = Quaternion::fromAxisAngle(Vec3f(0.0f, 0.0f, 1.0f), HalfPi);
    // 端点
    PICTOR_CHECK(isNearlyEqual(Quaternion::slerp(A, B, 0.0f), A, 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Quaternion::slerp(A, B, 1.0f), B, 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Quaternion::nlerp(A, B, 0.0f), A, 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Quaternion::nlerp(A, B, 1.0f), B, 1e-5f));
    // 中点绕 Z 45°: 输出单位四元数, 旋转向量 (1,0,0) → (√2/2, √2/2, 0)
    Quaternion const Mid = Quaternion::slerp(A, B, 0.5f);
    PICTOR_CHECK_NEAR(Mid.length(), 1.0f, 1e-5f);
    Vec3f const Rotated = Mid.rotate(Vec3f(1.0f, 0.0f, 0.0f));
    float const InvSqrt2 = 0.70710678f;
    PICTOR_CHECK_NEAR(Rotated.x(), InvSqrt2, 1e-5f);
    PICTOR_CHECK_NEAR(Rotated.y(), InvSqrt2, 1e-5f);
    // 最短弧: q 与 -q 的 slerp 应走短路径
    Quaternion const NegativeB = B * -1.0f;
    Quaternion const ShortPath = Quaternion::slerp(A, NegativeB, 0.5f);
    PICTOR_CHECK_NEAR(Quaternion::slerp(A, B, 0.5f).angleBetween(ShortPath), 0.0f, 1e-4f);
}

PICTOR_TEST_CASE(Quaternion_ExpLogRoundTrip)
{
    std::mt19937 Rng(99u);
    std::uniform_real_distribution<float> Distribution(-1.0f, 1.0f);
    for (int Trial = 0; Trial < 64; ++Trial) {
        Vec3f const RotationVector(Distribution(Rng), Distribution(Rng), Distribution(Rng));
        if (RotationVector.length() < 0.001f) {
            continue;
        }
        Quaternion const Q = Quaternion::exp(RotationVector);
        PICTOR_CHECK_NEAR(Q.length(), 1.0f, 1e-5f);
        Vec3f const Recovered = Q.log();
        PICTOR_CHECK(isNearlyEqual(Recovered, RotationVector, 1e-4f));
        // 旋转向量长度 == 旋转角
        Vec3f Axis;
        float Angle = 0.0f;
        Q.toAxisAngle(Axis, Angle);
        PICTOR_CHECK_NEAR(Angle, RotationVector.length(), 1e-4f);
    }
    // 恒等: log 为零向量
    PICTOR_CHECK(isNearlyEqual(Quaternion {}.log(), Vec3f {}, 1e-6f));
    PICTOR_CHECK(isNearlyEqual(Quaternion::exp(Vec3f {}), Quaternion {}, 1e-6f));
}

PICTOR_TEST_CASE(Quaternion_ArithmeticOperators)
{
    Quaternion const A(1.0f, 2.0f, 3.0f, 4.0f);
    Quaternion const B(5.0f, 6.0f, 7.0f, 8.0f);
    PICTOR_CHECK((A + B) == Quaternion(6.0f, 8.0f, 10.0f, 12.0f));
    PICTOR_CHECK((B - A) == Quaternion(4.0f, 4.0f, 4.0f, 4.0f));
    PICTOR_CHECK((A * 2.0f) == Quaternion(2.0f, 4.0f, 6.0f, 8.0f));
    PICTOR_CHECK((3.0f * A) == Quaternion(3.0f, 6.0f, 9.0f, 12.0f));
    Quaternion Accumulator = A;
    Accumulator += B;
    PICTOR_CHECK(Accumulator == Quaternion(6.0f, 8.0f, 10.0f, 12.0f));
}

PICTOR_TEST_CASE(Quaternion_TransformInterop)
{
    // Transform 使用四元数旋转: 与矩阵路径一致
    Transform const T {
        Vec3f(1.0f, -2.0f, 3.0f),
        Quaternion::fromAxisAngle(Vec3f(0.0f, 1.0f, 0.0f), 0.7f),
        Vec3f(2.0f, 2.0f, 2.0f),
    };
    Vec3f const Point(0.5f, 1.0f, -1.5f);
    PICTOR_CHECK(isNearlyEqual(T.transformPoint(Point), T.toMatrix().transformPoint(Point), 1e-5f));
    PICTOR_CHECK(isNearlyEqual(T.transformDirection(Point), T.toMatrix().transformDirection(Point), 1e-5f));
}

// 常量求值回归
static_assert(Quaternion {}.w() == 1.0f);
// (fromAxisAngle 依赖 std::sin/cos, 非 constexpr; 零轴回归见 Quaternion_AxisAngleRegression)
