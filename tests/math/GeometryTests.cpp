// GeometryTests.cpp — 矩形族/射线求交/视锥体提取与裁剪测试。

#include "TestFramework.h"

#include <infra/math/Geometry.hpp>
#include <infra/math/Matrix.hpp>

#include <cmath>
#include <cstdint>
#include <limits>

using namespace infra;

PICTOR_TEST_CASE(Geometry_RectangleBasics)
{
    Rectangle const R(10, 20, 30, 40);
    PICTOR_CHECK(R.contains(10, 20));      // 含左/下边界
    PICTOR_CHECK(!R.contains(40, 60));     // 不含右/上边界
    PICTOR_CHECK(R.contains(Vec2i(39, 59)));
    PICTOR_CHECK(!R.isEmpty());
    PICTOR_CHECK_EQ(R.area(), 1200);
    PICTOR_CHECK(Rectangle {}.isEmpty());
    PICTOR_CHECK(Rectangle(0, 0, -1, 5).isEmpty());
}

PICTOR_TEST_CASE(Geometry_RectangleOverflowRegression)
{
    // 回归: X + Width 在 int32 域内溢出; 宽类型计算必须给出正确的半开区间语义。
    // 矩形 [INT32_MAX-5, INT32_MAX+5) 在 int64 域内合法延伸越过 INT32_MAX,
    // 不应发生溢出 UB, 且区间语义正确:
    Rectangle const Extreme(std::numeric_limits<int32_t>::max() - 5, 0, 10, 10);
    PICTOR_CHECK(!Extreme.contains(std::numeric_limits<int32_t>::max() - 6, 5)); // 左边界外
    PICTOR_CHECK(Extreme.contains(std::numeric_limits<int32_t>::max() - 5, 5));  // 左边界
    PICTOR_CHECK(Extreme.contains(std::numeric_limits<int32_t>::max() - 1, 5));  // 区间内
    PICTOR_CHECK(!Extreme.contains(std::numeric_limits<int32_t>::min(), 5));
    Rectangle const Normal(0, 0, 100, 100);
    PICTOR_CHECK(!Normal.contains(200, 200));
    PICTOR_CHECK(Normal.contains(99, 99));
}

PICTOR_TEST_CASE(Geometry_RectangleSetOperations)
{
    Rectangle const A(0, 0, 10, 10);
    Rectangle const B(5, 5, 10, 10);
    PICTOR_CHECK(A.intersects(B));
    PICTOR_CHECK(!Rectangle(0, 0, 4, 4).intersects(Rectangle(5, 5, 4, 4)));
    Rectangle const Intersection = A.intersection(B);
    PICTOR_CHECK(Intersection == Rectangle(5, 5, 5, 5));
    PICTOR_CHECK(A.intersection(Rectangle(100, 100, 5, 5)).isEmpty());
    PICTOR_CHECK(A.united(B) == Rectangle(0, 0, 15, 15));
    PICTOR_CHECK(A.inflate(2) == Rectangle(-2, -2, 14, 14));
    PICTOR_CHECK(A.contains(Rectangle(2, 2, 3, 3)));
    PICTOR_CHECK(!A.contains(B));
    PICTOR_CHECK(A.contains(Rectangle {})); // 空矩形
}

PICTOR_TEST_CASE(Geometry_RectFloat)
{
    Rect const R(0.0f, 0.0f, 1.0f, 1.0f);
    PICTOR_CHECK(R.contains(Vec2f(0.5f, 0.5f)));
    PICTOR_CHECK(R.contains(Vec2f(1.0f, 1.0f))); // 闭区间
    PICTOR_CHECK(!R.contains(Vec2f(1.1f, 0.5f)));
    PICTOR_CHECK_NEAR(R.area(), 1.0f, 1e-6f);
    PICTOR_CHECK(R.intersects(Rect(0.5f, 0.5f, 2.0f, 2.0f)));
    PICTOR_CHECK(R.intersection(Rect(0.5f, 0.5f, 2.0f, 2.0f)) == Rect(0.5f, 0.5f, 0.5f, 0.5f));
    PICTOR_CHECK(R.united(Rect(2.0f, 2.0f, 1.0f, 1.0f)) == Rect(0.0f, 0.0f, 3.0f, 3.0f));
    PICTOR_CHECK(R.inflate(0.5f) == Rect(-0.5f, -0.5f, 2.0f, 2.0f));
}

PICTOR_TEST_CASE(Geometry_RaySphere)
{
    Sphere const S(Vec3f(0.0f, 0.0f, -5.0f), 1.0f);
    // 正中
    Ray const Forward(Vec3f(0.0f, 0.0f, 0.0f), Vec3f(0.0f, 0.0f, -1.0f));
    std::optional<float> const Hit = S.raycast(Forward);
    PICTOR_CHECK(Hit.has_value());
    PICTOR_CHECK_NEAR(*Hit, 4.0f, 1e-5f); // 表面在 z=-4
    PICTOR_CHECK(isNearlyEqual(Forward.getPoint(*Hit), Vec3f(0.0f, 0.0f, -4.0f), 1e-5f));
    // 错过
    Ray const Miss(Vec3f(0.0f, 3.0f, 0.0f), Vec3f(0.0f, 0.0f, -1.0f));
    PICTOR_CHECK(!S.raycast(Miss).has_value());
    // 反向
    Ray const Backward(Vec3f(0.0f, 0.0f, 0.0f), Vec3f(0.0f, 0.0f, 1.0f));
    PICTOR_CHECK(!S.raycast(Backward).has_value());
    // 起点在球内 → 0
    Ray const Inside(Vec3f(0.0f, 0.0f, -5.0f), Vec3f(0.0f, 0.0f, -1.0f));
    PICTOR_CHECK_NEAR(*S.raycast(Inside), 0.0f, 0.0f);
    // 球相交与包含
    PICTOR_CHECK(S.contains(Vec3f(0.0f, 0.0f, -5.5f)));
    PICTOR_CHECK(!S.contains(Vec3f(2.0f, 0.0f, -5.0f)));
    PICTOR_CHECK(S.intersects(Sphere(Vec3f(0.0f, 0.0f, -3.5f), 1.0f)));
    PICTOR_CHECK(!S.intersects(Sphere(Vec3f(10.0f, 0.0f, 0.0f), 1.0f)));
}

PICTOR_TEST_CASE(Geometry_PlaneAndAabb)
{
    Plane const Ground = Plane::fromPointNormal(Vec3f(0.0f, 0.0f, 0.0f), Vec3f(0.0f, 1.0f, 0.0f));
    PICTOR_CHECK_NEAR(Ground.signedDistance(Vec3f(0.0f, 2.0f, 0.0f)), 2.0f, 1e-6f);
    PICTOR_CHECK_NEAR(Ground.signedDistance(Vec3f(0.0f, -3.0f, 0.0f)), -3.0f, 1e-6f);
    Ray const Down(Vec3f(0.0f, 5.0f, 0.0f), Vec3f(0.0f, -1.0f, 0.0f));
    PICTOR_CHECK_NEAR(*Ground.raycast(Down), 5.0f, 1e-5f);
    // 平行 → 无交点; 背向 → 无交点(交点在起点后方)
    Ray const Parallel(Vec3f(0.0f, 5.0f, 0.0f), Vec3f(1.0f, 0.0f, 0.0f));
    PICTOR_CHECK(!Ground.raycast(Parallel).has_value());
    Ray const Up(Vec3f(0.0f, -5.0f, 0.0f), Vec3f(0.0f, -1.0f, 0.0f)); // 背向法线, 交点在后方
    PICTOR_CHECK(!Ground.raycast(Up).has_value());

    AABB const Box(Vec3f(-1.0f, -1.0f, -1.0f), Vec3f(1.0f, 1.0f, 1.0f));
    PICTOR_CHECK(Box.contains(Vec3f {}));
    PICTOR_CHECK(!Box.contains(Vec3f(1.5f, 0.0f, 0.0f)));
    Ray const ThroughBox(Vec3f(0.0f, 0.0f, -5.0f), Vec3f(0.0f, 0.0f, 1.0f));
    PICTOR_CHECK_NEAR(*Box.raycast(ThroughBox), 4.0f, 1e-5f);
    Ray const FromInside(Vec3f(0.0f, 0.0f, 0.0f), Vec3f(0.0f, 0.0f, 1.0f));
    PICTOR_CHECK_NEAR(*Box.raycast(FromInside), 0.0f, 1e-6f);
    Ray const ParallelOutside(Vec3f(0.0f, 2.0f, 0.0f), Vec3f(1.0f, 0.0f, 0.0f));
    PICTOR_CHECK(!Box.raycast(ParallelOutside).has_value());
    PICTOR_CHECK(isNearlyEqual(Box.center(), Vec3f {}, 1e-6f));
    PICTOR_CHECK(Box.expanded(Vec3f(2.0f, 0.0f, 0.0f)).Max == Vec3f(2.0f, 1.0f, 1.0f));
    PICTOR_CHECK(Box.intersects(AABB(Vec3f(0.5f, 0.5f, 0.5f), Vec3f(3.0f, 3.0f, 3.0f))));
    // 变换: 平移后的 AABB
    Mat4f const Translation = Mat4f::translation(Vec3f(10.0f, 0.0f, 0.0f));
    AABB const Moved = Box.transformed(Translation);
    PICTOR_CHECK_NEAR(Moved.Min.x(), 9.0f, 1e-5f);
    PICTOR_CHECK_NEAR(Moved.Max.x(), 11.0f, 1e-5f);
}

PICTOR_TEST_CASE(Geometry_Triangle)
{
    Triangle const Tri(
        Vec3f(0.0f, 0.0f, 0.0f),
        Vec3f(1.0f, 0.0f, 0.0f),
        Vec3f(0.0f, 1.0f, 0.0f));
    PICTOR_CHECK_NEAR(Tri.area(), 0.5f, 1e-6f);
    PICTOR_CHECK(Tri.normal() == Vec3f(0.0f, 0.0f, 1.0f));

    // 正面命中(逆时针绕序, 从 +Z 看)
    Ray const Hit(Vec3f(0.25f, 0.25f, 5.0f), Vec3f(0.0f, 0.0f, -1.0f));
    std::optional<Vec3f> const Result = Tri.raycast(Hit);
    PICTOR_CHECK(Result.has_value());
    PICTOR_CHECK_NEAR((*Result).x(), 5.0f, 1e-5f);  // t
    PICTOR_CHECK_NEAR((*Result).y(), 0.25f, 1e-5f); // u
    PICTOR_CHECK_NEAR((*Result).z(), 0.25f, 1e-5f); // v
    PICTOR_CHECK(isNearlyEqual(Hit.getPoint((*Result).x()), Vec3f(0.25f, 0.25f, 0.0f), 1e-5f));

    // 外部点
    Ray const Outside(Vec3f(0.75f, 0.75f, 5.0f), Vec3f(0.0f, 0.0f, -1.0f));
    PICTOR_CHECK(!Tri.raycast(Outside).has_value());

    // 背面剔除: 从 -Z 侧照射
    Ray const FromBehind(Vec3f(0.25f, 0.25f, -5.0f), Vec3f(0.0f, 0.0f, 1.0f));
    PICTOR_CHECK(!Tri.raycast(FromBehind, true).has_value());
    PICTOR_CHECK(Tri.raycast(FromBehind, false).has_value());

    // 平行
    Ray const Parallel(Vec3f(0.0f, 0.0f, 5.0f), Vec3f(1.0f, 0.0f, 0.0f));
    PICTOR_CHECK(!Tri.raycast(Parallel).has_value());

    // 重心坐标
    float U = 0.0f;
    float V = 0.0f;
    Tri.barycentric(Vec3f(0.25f, 0.25f, 0.0f), U, V);
    PICTOR_CHECK_NEAR(U, 0.25f, 1e-5f);
    PICTOR_CHECK_NEAR(V, 0.25f, 1e-5f);
}

PICTOR_TEST_CASE(Geometry_Frustum)
{
    // 透视视锥: 原点观察者, fov 90°, near 0.1, far 100
    Mat4f const Projection = Mat4f::perspective(HalfPi, 1.0f, 0.1f, 100.0f);
    Frustum const F = Frustum::extractFromMatrix(Projection);
    // 观察者前方近处与远处(相机空间 -Z)在体内
    PICTOR_CHECK(F.contains(Vec3f(0.0f, 0.0f, -0.5f)));
    PICTOR_CHECK(F.contains(Vec3f(0.0f, 0.0f, -50.0f)));
    PICTOR_CHECK(F.contains(Vec3f(0.05f, 0.05f, -1.0f)));
    // 太近/太远/侧面在体外
    PICTOR_CHECK(!F.contains(Vec3f(0.0f, 0.0f, -0.01f)));
    PICTOR_CHECK(!F.contains(Vec3f(0.0f, 0.0f, -500.0f)));
    PICTOR_CHECK(!F.contains(Vec3f(10.0f, 0.0f, -1.0f)));
    // 背后在体外
    PICTOR_CHECK(!F.contains(Vec3f(0.0f, 0.0f, 0.5f)));

    // AABB 相交测试
    PICTOR_CHECK(F.intersects(AABB(Vec3f(-0.1f, -0.1f, -0.2f), Vec3f(0.1f, 0.1f, -0.11f))));
    PICTOR_CHECK(!F.intersects(AABB(Vec3f(5.0f, 5.0f, 5.0f), Vec3f(6.0f, 6.0f, 6.0f))));

    // 球相交测试
    PICTOR_CHECK(F.intersects(Sphere(Vec3f(0.0f, 0.0f, -1.0f), 0.2f)));
    PICTOR_CHECK(!F.intersects(Sphere(Vec3f(0.0f, 0.0f, -200.0f), 1.0f)));

    // 反向 Z 视锥同样有效
    Mat4f const ProjectionReversed = Mat4f::perspectiveReversedZ(HalfPi, 1.0f, 0.1f, 100.0f);
    Frustum const FReversed = Frustum::extractFromMatrix(ProjectionReversed);
    PICTOR_CHECK(FReversed.contains(Vec3f(0.0f, 0.0f, -50.0f)));
    PICTOR_CHECK(!FReversed.contains(Vec3f(0.0f, 0.0f, -500.0f)));
}
