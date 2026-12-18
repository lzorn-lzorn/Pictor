// VectorTests.cpp — 向量运算、整型溢出修复回归、归一化阈值、几何关系判断。

#include "TestFramework.h"

#include <infra/math/Hash.hpp>
#include <infra/math/Vector.hpp>

#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_set>

using namespace infra;

PICTOR_TEST_CASE(Vector_Arithmetic)
{
    Vec3f const A(1.0f, 2.0f, 3.0f);
    Vec3f const B(4.0f, 5.0f, 6.0f);
    PICTOR_CHECK((A + B) == Vec3f(5.0f, 7.0f, 9.0f));
    PICTOR_CHECK((B - A) == Vec3f(3.0f, 3.0f, 3.0f));
    PICTOR_CHECK((A * B) == Vec3f(4.0f, 10.0f, 18.0f));
    PICTOR_CHECK((A * 2.0f) == Vec3f(2.0f, 4.0f, 6.0f));
    PICTOR_CHECK((2.0f * A) == Vec3f(2.0f, 4.0f, 6.0f));
    PICTOR_CHECK((A / 2.0f) == Vec3f(0.5f, 1.0f, 1.5f));
    PICTOR_CHECK((2.0f / A) == Vec3f(2.0f, 1.0f, 2.0f / 3.0f)); // 标量/向量(新增)
    PICTOR_CHECK((-A) == Vec3f(-1.0f, -2.0f, -3.0f));
    PICTOR_CHECK_NEAR(A.dot(B), 32.0f, 1e-6f);
    PICTOR_CHECK(Vec3f::cross(A, B) == Vec3f(-3.0f, 6.0f, -3.0f));
    PICTOR_CHECK_NEAR(Vec2f::cross(Vec2f(1.0f, 0.0f), Vec2f(0.0f, 1.0f)), 1.0f, 1e-6f);
}

PICTOR_TEST_CASE(Vector_LengthNormalize)
{
    Vec3f const A(3.0f, 4.0f, 0.0f);
    PICTOR_CHECK_NEAR(A.lengthSquared(), 25.0f, 1e-5f);
    PICTOR_CHECK_NEAR(A.length(), 5.0f, 1e-5f);
    Vec3f const N = A.normalized();
    PICTOR_CHECK_NEAR(N.length(), 1.0f, 1e-6f);
    PICTOR_CHECK(N == Vec3f(0.6f, 0.8f, 0.0f));

    // 退化回退与原地行为
    PICTOR_CHECK(Vec3f {}.normalized() == Vec3f {});
    PICTOR_CHECK(Vec3f {}.normalized(Vec3f(1.0f, 0.0f, 0.0f)) == Vec3f(1.0f, 0.0f, 0.0f));
    Vec3f Degenerate {};
    Degenerate.normalize();
    PICTOR_CHECK(Degenerate == Vec3f {});

    // 阈值回归: 长度 1e-6 的方向向量是合法输入(旧实现会误判退化)
    Vec3f const Small(1.0e-6f, 0.0f, 0.0f);
    Vec3f const SmallNormalized = Small.normalized();
    PICTOR_CHECK_NEAR(SmallNormalized.x(), 1.0f, 1e-5f);

    // 快速归一化: 单位长度误差在承诺范围内
    PICTOR_CHECK_NEAR(A.normalizedFast().length(), 1.0f, 5.0e-4f);
    Vec3f Mutable = A;
    Mutable.normalizeFast();
    PICTOR_CHECK_NEAR(Mutable.length(), 1.0f, 5.0e-4f);
}

PICTOR_TEST_CASE(Vector_IntegerOverflowRegression)
{
    // 回归: 65536^2 超出 int32; 旧实现整型溢出 UB, 新实现饱和到 INT32_MAX
    Vec4i const Huge(65536, 0, 0, 0);
    PICTOR_CHECK_EQ(Huge.lengthSquared(), std::numeric_limits<int32_t>::max());
    // 常规值不受影响
    Vec3i const Normal(3, 4, 0);
    PICTOR_CHECK_EQ(Normal.lengthSquared(), 25);
    PICTOR_CHECK_EQ(Normal.dot(Vec3i(1, 1, 1)), 7);
    // 负值向量的点积
    PICTOR_CHECK_EQ(Vec2i(-2, 3).dot(Vec2i(4, 5)), 7);
    PICTOR_CHECK_NEAR(Vec2i(3, 4).length(), 5.0f, 1e-6f);
}

PICTOR_TEST_CASE(Vector_ComponentwiseHelpers)
{
    Vec3f const A(1.0f, 4.0f, -2.0f);
    Vec3f const B(3.0f, 2.0f, 5.0f);
    PICTOR_CHECK(componentMin(A, B) == Vec3f(1.0f, 2.0f, -2.0f));
    PICTOR_CHECK(componentMax(A, B) == Vec3f(3.0f, 4.0f, 5.0f));
    PICTOR_CHECK(abs(A) == Vec3f(1.0f, 4.0f, 2.0f));
    PICTOR_CHECK(floor(Vec3f(1.5f, -1.5f, 0.0f)) == Vec3f(1.0f, -2.0f, 0.0f));
    PICTOR_CHECK(ceil(Vec3f(1.5f, -1.5f, 0.0f)) == Vec3f(2.0f, -1.0f, 0.0f));
    PICTOR_CHECK(round(Vec3f(1.5f, -1.5f, 0.0f)) == Vec3f(2.0f, -2.0f, 0.0f));
    PICTOR_CHECK(clamp(Vec3f(-1.0f, 0.5f, 2.0f), 0.0f, 1.0f) == Vec3f(0.0f, 0.5f, 1.0f));
    PICTOR_CHECK(clamp(Vec3f(-1.0f, 0.5f, 2.0f), Vec3f(0.0f, 0.4f, 0.0f), Vec3f(1.0f, 1.0f, 1.0f))
                 == Vec3f(0.0f, 0.5f, 1.0f));
    PICTOR_CHECK_NEAR(A.sum(), 3.0f, 1e-6f);
    PICTOR_CHECK_EQ(A.minComponent(), -2.0f);
    PICTOR_CHECK_EQ(A.maxComponent(), 4.0f);
    PICTOR_CHECK(isNearlyEqual(Vec3f(1.0f, 2.0f, 3.0f), Vec3f(1.0f + 1e-7f, 2.0f, 3.0f)));
    PICTOR_CHECK(!isNearlyEqual(Vec3f(1.0f, 2.0f, 3.0f), Vec3f(1.5f, 2.0f, 3.0f)));
}

PICTOR_TEST_CASE(Vector_InterpolationAndMotion)
{
    Vec3f const From(0.0f, 0.0f, 0.0f);
    Vec3f const To(10.0f, 0.0f, 0.0f);
    PICTOR_CHECK(From.lerp(To, 0.25f) == Vec3f(2.5f, 0.0f, 0.0f));
    PICTOR_CHECK(lerp(From, To, 0.5f) == Vec3f(5.0f, 0.0f, 0.0f));
    PICTOR_CHECK(From.moveTowards(To, 3.0f) == Vec3f(3.0f, 0.0f, 0.0f));
    PICTOR_CHECK(From.moveTowards(To, 20.0f) == To);
    PICTOR_CHECK(From.moveTowards(From, 1.0f) == From); // 零距离
    PICTOR_CHECK_NEAR(From.distance(To), 10.0f, 1e-6f);
    PICTOR_CHECK_NEAR(From.distanceSquared(To), 100.0f, 1e-5f);
}

PICTOR_TEST_CASE(Vector_ReflectRefractProject)
{
    // 反射: (1,-1,0) 关于 (0,1,0) → (1,1,0)
    Vec3f const Reflected = Vec3f(1.0f, -1.0f, 0.0f).reflect(Vec3f(0.0f, 1.0f, 0.0f));
    PICTOR_CHECK(isNearlyEqual(Reflected, Vec3f(1.0f, 1.0f, 0.0f), 1e-6f));

    // 折射: 45° 入射, 空气 -> 玻璃(eta = 1/1.5)
    Vec3f const Incident = Vec3f(0.0f, -1.0f, 0.0f).normalized(); // 竖直入射无偏转
    Vec3f const Refracted = Incident.refract(Vec3f(0.0f, 1.0f, 0.0f), 1.0f / 1.5f);
    PICTOR_CHECK(isNearlyEqual(Refracted, Vec3f(0.0f, -1.0f, 0.0f), 1e-6f));
    // 全反射: 掠入射
    Vec3f const Grazing = Vec3f(1.0f, -1e-6f, 0.0f).normalized();
    PICTOR_CHECK(Grazing.refract(Vec3f(0.0f, 1.0f, 0.0f), 1.5f) == Vec3f {});

    // 投影
    PICTOR_CHECK(isNearlyEqual(Vec3f(3.0f, 4.0f, 0.0f).project(Vec3f(1.0f, 0.0f, 0.0f)),
                               Vec3f(3.0f, 0.0f, 0.0f), 1e-6f));
    PICTOR_CHECK(isNearlyEqual(Vec3f(3.0f, 4.0f, 0.0f).projectOnPlane(Vec3f(0.0f, 0.0f, 1.0f)),
                               Vec3f(3.0f, 4.0f, 0.0f), 1e-6f));
    PICTOR_CHECK(Vec3f(1.0f, 0.0f, 0.0f).project(Vec3f {}) == Vec3f {}); // 退化目标
}

PICTOR_TEST_CASE(Vector_AngleBetween)
{
    PICTOR_CHECK_NEAR(angleBetween(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(0.0f, 1.0f, 0.0f)), HalfPi, 1e-6f);
    PICTOR_CHECK_NEAR(angleBetween(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(1.0f, 0.0f, 0.0f)), 0.0f, 1e-6f);
    PICTOR_CHECK_NEAR(angleBetween(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(-1.0f, 0.0f, 0.0f)), Pi, 1e-6f);
    PICTOR_CHECK_NEAR(angleBetween(Vec3f {}, Vec3f(1.0f, 0.0f, 0.0f)), 0.0f, 0.0f); // 退化 → 0
}

PICTOR_TEST_CASE(Vector_ParallelVertical)
{
    PICTOR_CHECK(isParallel(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(2.0f, 0.0f, 0.0f)));
    PICTOR_CHECK(isParallel(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(-3.0f, 0.0f, 0.0f)));
    PICTOR_CHECK(!isParallel(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(0.0f, 1.0f, 0.0f)));
    PICTOR_CHECK(isVertical(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(0.0f, 5.0f, 0.0f)));
    PICTOR_CHECK(!isVertical(Vec3f(1.0f, 0.0f, 0.0f), Vec3f(1.0f, 0.1f, 0.0f)));
    PICTOR_CHECK(isParallel(Vec2f(1.0f, 2.0f), Vec2f(2.0f, 4.0f)));
    // 退化向量不再误报(修复: 旧实现零向量与一切平行/垂直)
    PICTOR_CHECK(!isParallel(Vec3f {}, Vec3f(1.0f, 0.0f, 0.0f)));
    PICTOR_CHECK(!isVertical(Vec3f {}, Vec3f(1.0f, 0.0f, 0.0f)));
}

PICTOR_TEST_CASE(Vector_AliasesAndInterop)
{
    static_assert(std::is_same_v<Vec3u, Vector<uint32_t, 3>>);
    static_assert(std::is_same_v<Vec3d, Vector<double, 3>>);
    static_assert(sizeof(Vec4f) == 16);
    static_assert(alignof(Vec4f) >= 16); // SIMD 对齐
    static_assert(sizeof(Vec3f) == 12);
    Vec4f const A(1.0f, 2.0f, 3.0f, 4.0f);
    PICTOR_CHECK_EQ(A.data()[3], 4.0f);
    Vec3f const FromArray(std::array {1.0f, 2.0f, 3.0f});
    PICTOR_CHECK(FromArray == Vec3f(1.0f, 2.0f, 3.0f));
    PICTOR_CHECK(Vec2i(1, 2).asTuple() == std::make_tuple(1, 2));
    PICTOR_CHECK_EQ(Vec3f(1.5f, 2.5f, 3.0f).toString(), "(1.5, 2.5, 3)");
}

PICTOR_TEST_CASE(Vector_HashSupport)
{
    // std::hash 特化: 可在无序容器中作为键(网格/体素)
    std::unordered_set<Vec3i> Set;
    Set.insert(Vec3i(1, 2, 3));
    PICTOR_CHECK(Set.contains(Vec3i(1, 2, 3)));
    PICTOR_CHECK(!Set.contains(Vec3i(3, 2, 1)));
    // 浮点: -0 与 +0 同键
    std::unordered_set<Vec3f> FloatSet;
    FloatSet.insert(Vec3f(0.0f, 1.0f, 2.0f));
    PICTOR_CHECK(FloatSet.contains(Vec3f(-0.0f, 1.0f, 2.0f)));
}

// 常量求值回归
static_assert(Vector<float, 3>(1.0f, 2.0f, 3.0f).dot(Vector<float, 3>(4.0f, 5.0f, 6.0f)) == 32.0f);
static_assert(Vec2i(3, 4).lengthSquared() == 25);
static_assert(Vector<float, 4>::axisZ()[2] == 1.0f);
