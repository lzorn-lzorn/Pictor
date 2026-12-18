// MatrixTests.cpp — 矩阵乘法(SIMD 一致性)/行列式/逆/仿射构造/投影/视图/上传布局。

#include "TestFramework.h"

#include <infra/math/Matrix.hpp>
#include <infra/math/Quaternion.hpp>
#include <infra/math/Transform.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <random>

using namespace infra;

PICTOR_TEST_CASE(Matrix_BasicArithmetic)
{
    Mat3f const Identity = Mat3f::identity();
    PICTOR_CHECK((Identity[0] == std::array {1.0f, 0.0f, 0.0f}));
    PICTOR_CHECK(Identity[2][2] == 1.0f);

    Mat3f A {};
    A[0] = {1.0f, 2.0f, 3.0f};
    A[1] = {4.0f, 5.0f, 6.0f};
    A[2] = {7.0f, 8.0f, 10.0f};
    Mat3f const B = A + A;
    PICTOR_CHECK((B[0] == std::array {2.0f, 4.0f, 6.0f}));
    PICTOR_CHECK((A - A) == Mat3f::zero());
    PICTOR_CHECK((A * 2.0f) == B);
    PICTOR_CHECK((2.0f * A) == B);
    PICTOR_CHECK((B / 2.0f) == A);

    Mat3f const Transposed = A.transpose();
    PICTOR_CHECK_EQ(Transposed[0][2], 7.0f);
    PICTOR_CHECK_EQ(Transposed[2][0], 3.0f);
}

PICTOR_TEST_CASE(Matrix_MultiplyIdentityAndKnown)
{
    Mat4f const M {{{
        {1.0f, 2.0f, 3.0f, 4.0f},
        {5.0f, 6.0f, 7.0f, 8.0f},
        {9.0f, 10.0f, 11.0f, 12.0f},
        {13.0f, 14.0f, 15.0f, 16.0f},
    }}};
    Mat4f const Identity = Mat4f::identity();
    PICTOR_CHECK(multiply(M, Identity) == M);
    PICTOR_CHECK(multiply(Identity, M) == M);
    PICTOR_CHECK((M * Identity) == M);

    // 已知乘积
    Mat4f const I2 {{{
        {0.0f, 1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
    }}};
    Mat4f const Product = multiply(I2, M);
    PICTOR_CHECK((Product[0] == std::array {5.0f, 6.0f, 7.0f, 8.0f}));
    PICTOR_CHECK((Product[1] == std::array {1.0f, 2.0f, 3.0f, 4.0f}));
    PICTOR_CHECK((Product[2] == std::array {13.0f, 14.0f, 15.0f, 16.0f}));
    PICTOR_CHECK((Product[3] == std::array {9.0f, 10.0f, 11.0f, 12.0f}));

    // 矩阵乘向量(列向量约定)
    Mat4f const Translation = Mat4f::translation(Vec3f(1.0f, 2.0f, 3.0f));
    Vec4f const Point(0.0f, 0.0f, 0.0f, 1.0f);
    PICTOR_CHECK((Translation * Point) == Vec4f(1.0f, 2.0f, 3.0f, 1.0f));

    // 行向量乘矩阵
    Vec4f const Row(1.0f, 0.0f, 0.0f, 0.0f);
    PICTOR_CHECK((Row * Translation) == Vec4f(1.0f, 0.0f, 0.0f, 1.0f));
}

PICTOR_TEST_CASE(Matrix_DeterminantAndInverse)
{
    Mat2f const M2 {{{
        {4.0f, 7.0f},
        {2.0f, 6.0f},
    }}};
    PICTOR_CHECK_NEAR(M2.determinant(), 10.0f, 1e-5f);
    PICTOR_CHECK(isNearlyEqual((multiply(M2, M2.inverse())), Mat2f::identity(), 1e-5f));

    Mat3f const M3 {{{
        {3.0f, 0.0f, 2.0f},
        {2.0f, 0.0f, -2.0f},
        {0.0f, 1.0f, 1.0f},
    }}};
    PICTOR_CHECK_NEAR(M3.determinant(), 10.0f, 1e-4f);
    PICTOR_CHECK(isNearlyEqual(multiply(M3, M3.inverse()), Mat3f::identity(), 1e-4f));

    Mat3f const Singular {{{
        {1.0f, 2.0f, 3.0f},
        {2.0f, 4.0f, 6.0f},
        {1.0f, 1.0f, 1.0f},
    }}};
    Mat3f Out = Mat3f::identity();
    PICTOR_CHECK(!Singular.tryInverse(Out));
    PICTOR_CHECK(Out == Mat3f::identity()); // 失败时保持原值

    // 4x4 逆: 随机可逆矩阵的 M * M^-1 == I(SIMD 路径一致性同时被覆盖)
    std::mt19937 Rng(12345u);
    std::uniform_real_distribution<float> Distribution(-2.0f, 2.0f);
    for (int Trial = 0; Trial < 64; ++Trial) {
        Mat4f Random {};
        for (size_t Row = 0; Row < 4; ++Row) {
            for (size_t Column = 0; Column < 4; ++Column) {
                Random[Row][Column] = Distribution(Rng);
            }
        }
        Random[3] = {0.0f, 0.0f, 0.0f, 1.0f};
        Mat4f Inverse {};
        bool const Invertible = Random.tryInverse(Inverse);
        if (!Invertible) {
            continue;
        }
        Mat4f const Product = multiply(Random, Inverse);
        for (size_t Row = 0; Row < 4; ++Row) {
            for (size_t Column = 0; Column < 4; ++Column) {
                float const Expected = Row == Column ? 1.0f : 0.0f;
                PICTOR_CHECK_NEAR(Product[Row][Column], Expected, 2e-3f);
            }
        }
    }
}

PICTOR_TEST_CASE(Matrix_AffineConstructors)
{
    Mat4f const T = Mat4f::translation(Vec3f(2.0f, 0.0f, 0.0f));
    PICTOR_CHECK(T.transformPoint(Vec3f(1.0f, 1.0f, 1.0f)) == Vec3f(3.0f, 1.0f, 1.0f));
    PICTOR_CHECK(T.transformDirection(Vec3f(1.0f, 1.0f, 1.0f)) == Vec3f(1.0f, 1.0f, 1.0f));

    Mat4f const S = Mat4f::scaling(Vec3f(2.0f, 3.0f, 4.0f));
    PICTOR_CHECK(S.transformPoint(Vec3f(1.0f, 1.0f, 1.0f)) == Vec3f(2.0f, 3.0f, 4.0f));

    Mat4f const R = Mat4f::rotationZ(HalfPi);
    Vec3f const Rotated = R.transformPoint(Vec3f(1.0f, 0.0f, 0.0f));
    PICTOR_CHECK_NEAR(Rotated.x(), 0.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Rotated.y(), 1.0f, 1e-6f);
}

PICTOR_TEST_CASE(Matrix_PerspectiveOrtho)
{
    // 标准透视: 近平面 → z_ndc = 0, 远平面 → 1
    Mat4f const P = Mat4f::perspective(HalfPi, 1.0f, 0.1f, 100.0f);
    Vec4f NearPoint = P * Vec4f(0.0f, 0.0f, -0.1f, 1.0f);
    PICTOR_CHECK_NEAR(NearPoint.z() / NearPoint.w(), 0.0f, 1e-5f);
    Vec4f FarPoint = P * Vec4f(0.0f, 0.0f, -100.0f, 1.0f);
    PICTOR_CHECK_NEAR(FarPoint.z() / FarPoint.w(), 1.0f, 1e-5f);

    // 反向 Z: 近 → 1, 远 → 0
    Mat4f const Pr = Mat4f::perspectiveReversedZ(HalfPi, 1.0f, 0.1f, 100.0f);
    Vec4f NearPointR = Pr * Vec4f(0.0f, 0.0f, -0.1f, 1.0f);
    PICTOR_CHECK_NEAR(NearPointR.z() / NearPointR.w(), 1.0f, 1e-5f);
    Vec4f FarPointR = Pr * Vec4f(0.0f, 0.0f, -100.0f, 1.0f);
    PICTOR_CHECK_NEAR(FarPointR.z() / FarPointR.w(), 0.0f, 1e-5f);

    // 反向 Z 无限远: z = -∞ → 0
    Mat4f const PrInf = Mat4f::perspectiveReversedZ(HalfPi, 1.0f, 0.1f, Infinity<float>);
    Vec4f FarInf = PrInf * Vec4f(0.0f, 0.0f, -1.0e30f, 1.0f);
    PICTOR_CHECK_NEAR(FarInf.z() / FarInf.w(), 0.0f, 1e-3f);

    // 正交: 近 → 0, 远 → 1; XY 线性映射
    Mat4f const O = Mat4f::ortho(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 10.0f);
    Vec4f const OrthoNear = O * Vec4f(0.0f, 0.0f, -0.1f, 1.0f);
    PICTOR_CHECK_NEAR(OrthoNear.z(), 0.0f, 1e-6f);
    Vec4f const OrthoFar = O * Vec4f(0.0f, 0.0f, -10.0f, 1.0f);
    PICTOR_CHECK_NEAR(OrthoFar.z(), 1.0f, 1e-6f);
    PICTOR_CHECK_NEAR((O * Vec4f(0.5f, -0.25f, -1.0f, 1.0f)).x(), 0.5f, 1e-6f);
}

PICTOR_TEST_CASE(Matrix_LookAt)
{
    Vec3f const Eye(0.0f, 0.0f, 5.0f);
    Vec3f const Center(0.0f, 0.0f, 0.0f);
    Vec3f const Up(0.0f, 1.0f, 0.0f);
    Mat4f const View = Mat4f::lookAt(Eye, Center, Up);
    // 眼睛在摄像机空间原点
    PICTOR_CHECK(isNearlyEqual(View.transformPoint(Eye), Vec3f {}, 1e-5f));
    // 注视点在 -Z 上
    Vec3f const CenterInView = View.transformPoint(Center);
    PICTOR_CHECK_NEAR(CenterInView.x(), 0.0f, 1e-5f);
    PICTOR_CHECK_NEAR(CenterInView.y(), 0.0f, 1e-5f);
    PICTOR_CHECK_LT(CenterInView.z(), 0.0f);
    // 头顶的物体会出现在 +Y
    Vec3f const Above = View.transformPoint(Eye + Up);
    PICTOR_CHECK_GT(Above.y(), 0.0f);
}

PICTOR_TEST_CASE(Matrix_ColumnMajorUpload)
{
    Mat4f const M {{{
        {1.0f, 2.0f, 3.0f, 4.0f},
        {5.0f, 6.0f, 7.0f, 8.0f},
        {9.0f, 10.0f, 11.0f, 12.0f},
        {13.0f, 14.0f, 15.0f, 16.0f},
    }}};
    float ColumnMajor[16] {};
    M.toColumnMajorArray(ColumnMajor);
    // 列主序 = 转置后的线性排布
    for (size_t Row = 0; Row < 4; ++Row) {
        for (size_t Column = 0; Column < 4; ++Column) {
            PICTOR_CHECK_EQ(ColumnMajor[Column * 4 + Row], M[Row][Column]);
        }
    }
    // 与 transpose 数据一致
    Mat4f const Transposed = M.transpose();
    for (size_t Index = 0; Index < 16; ++Index) {
        PICTOR_CHECK_EQ(ColumnMajor[Index], Transposed.data()[Index]);
    }
}

PICTOR_TEST_CASE(Matrix_QuaternionConsistency)
{
    // 四元数矩阵与 rotate 在随机旋转上一致
    std::mt19937 Rng(777u);
    std::uniform_real_distribution<float> AxisDistribution(-1.0f, 1.0f);
    std::uniform_real_distribution<float> AngleDistribution(-Pi, Pi);
    std::uniform_real_distribution<float> PointDistribution(-2.0f, 2.0f);
    for (int Trial = 0; Trial < 64; ++Trial) {
        Vec3f Axis(AxisDistribution(Rng), AxisDistribution(Rng), AxisDistribution(Rng));
        if (Axis.lengthSquared() < 0.01f) {
            continue;
        }
        Quaternion const Q = Quaternion::fromAxisAngle(Axis.normalized(), AngleDistribution(Rng));
        Vec3f const Point(PointDistribution(Rng), PointDistribution(Rng), PointDistribution(Rng));
        Vec3f const ViaQuaternion = Q.rotate(Point);
        Vec3f const ViaMatrix = Q.toMatrix4().transformPoint(Point);
        PICTOR_CHECK(isNearlyEqual(ViaQuaternion, ViaMatrix, 1e-5f));
    }
}

PICTOR_TEST_CASE(Matrix_TransformRoundTrip)
{
    Transform const T {
        Vec3f(1.0f, 2.0f, 3.0f),
        Quaternion::fromAxisAngle(Vec3f(0.0f, 1.0f, 0.0f).normalized(), 1.0f),
        Vec3f(2.0f, 1.0f, 0.5f),
    };
    Mat4f const M = T.toMatrix();
    Mat4f const Inverse = T.toInverseMatrix();
    PICTOR_CHECK(isNearlyEqual(multiply(M, Inverse), Mat4f::identity(), 1e-4f));

    // 分解往返
    Transform const Decomposed = Transform::fromMatrix(M);
    PICTOR_CHECK(isNearlyEqual(Decomposed.Position, T.Position, 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Decomposed.Scale, T.Scale, 1e-5f));
    PICTOR_CHECK(isNearlyEqual(Decomposed.Rotation, T.Rotation, 1e-5f));

    // 点变换往返
    Vec3f const Point(0.5f, -1.0f, 2.0f);
    PICTOR_CHECK(isNearlyEqual(T.inverseTransformPoint(T.transformPoint(Point)), Point, 1e-4f));
    // 合成与矩阵一致
    Transform const Parent {
        Vec3f(10.0f, 0.0f, 0.0f),
        Quaternion::fromAxisAngle(Vec3f(0.0f, 0.0f, 1.0f).normalized(), HalfPi),
        Vec3f(1.0f, 1.0f, 1.0f),
    };
    Mat4f const ComposedMatrix = multiply(Parent.toMatrix(), T.toMatrix());
    Mat4f const ComposedTransformMatrix = (Parent * T).toMatrix();
    for (size_t Row = 0; Row < 4; ++Row) {
        for (size_t Column = 0; Column < 4; ++Column) {
            PICTOR_CHECK_NEAR(ComposedMatrix[Row][Column], ComposedTransformMatrix[Row][Column], 1e-5f);
        }
    }
}

// 常量求值回归(SIMD 分支不参与常量求值, 标量循环语义)
static_assert(Mat4f::identity()[2][2] == 1.0f);
static_assert(multiply(Mat4f::identity(), Mat4f::identity()) == Mat4f::identity());
static_assert(Mat2f::identity().determinant() == 1);
