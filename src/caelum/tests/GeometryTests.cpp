// GeometryTests.cpp — 锚点/轴心/变换几何 + 锚点布局(WidgetGeometry/Layout).

#include "TestUi.hpp"

namespace caelum::test {

namespace {

constexpr float Eps = 1e-4f;

bool Near(float L, float R)
{
    return std::fabs(L - R) <= Eps;
}

bool NearPoint(Point L, Point R)
{
    return Near(L.x(), R.x()) && Near(L.y(), R.y());
}

} // namespace

CAELUM_TEST(anchorPointMath)
{
    // anchorPoint = parentOrigin + anchor * parentsize + position.
    const Vec2f P = WidgetGeometry::anchorPoint({10, 20}, {100, 200}, {0.5f, 0.5f}, {0, 0});
    CAELUM_CHECK(Near(P.x(), 60) && Near(P.y(), 120));
    const Vec2f Q = WidgetGeometry::anchorPoint({0, 0}, {100, 100}, {1, 1}, {5, -5});
    CAELUM_CHECK(Near(Q.x(), 105) && Near(Q.y(), 95));
}

CAELUM_TEST(OriginPivotRoundtrip)
{
    const Vec2f Origin = WidgetGeometry::originFromPivot({60, 120}, {0.5f, 0.5f}, {40, 20});
    CAELUM_CHECK(Near(Origin.x(), 40) && Near(Origin.y(), 110));
    const Vec2f Pivot = WidgetGeometry::pivotFromOrigin({40, 110}, {0.5f, 0.5f}, {40, 20});
    CAELUM_CHECK(Near(Pivot.x(), 60) && Near(Pivot.y(), 120));
}

CAELUM_TEST(TransformInvertRoundtrip)
{
    const Transform T = WidgetGeometry::localToParent({30, 40}, {0.5f, 0.5f}, {100, 60}, 0.7f);
    const Transform Inv = WidgetGeometry::invert(T);
    const Point Original{23, 17};
    const Point Roundtrip = Inv.transformPoint(T.transformPoint(Original));
    CAELUM_CHECK(NearPoint(Roundtrip, Original));
}

CAELUM_TEST(RenderTransformKeepsPivotFixed)
{
    // 旋转绕局部轴心: 局部轴心点映射到 (Bounds 原点 + 轴心) + 平移(参考语义).
    const Rect Bounds{100, 50, 200, 80};
    const RenderTransform RT{{1, 1}, 1.2f, {0, 0}, {0.5f, 0.5f}};
    const Transform T = WidgetGeometry::computeRenderTransform(Bounds, RT);
    const Point LocalPivot{100, 40};   // Bounds.W * 0.5, Bounds.H * 0.5
    const Point Expected{200, 90};     // Bounds 原点 + 轴心
    CAELUM_CHECK(NearPoint(T.transformPoint(LocalPivot), Expected));
}

CAELUM_TEST(TransformComposeOrder)
{
    // 先旋转后平移: 平移被旋转改变方向(与参考 compose 语义一致).
    const Transform R = WidgetGeometry::rotation(1.5707963f);   // 90°
    const Transform T = WidgetGeometry::translation({10, 0});
    const Transform Composed = R.compose(T);
    // 点 (0,0) → 先平移到 (10,0) 再旋转 90° → (0,10).
    const Point Result = Composed.transformPoint({0, 0});
    CAELUM_CHECK(Near(Result.x(), 0) && Near(Result.y(), 10));
}

CAELUM_TEST(AnchorLayoutPresets)
{
    Layout L;
    L.setPreset(LayoutPreset::StretchAll);
    CAELUM_CHECK(L.Anchor.Min == Vec2f{0, 0} && L.Anchor.Max == Vec2f{1, 1});
    CAELUM_CHECK(L.Pivot == Vec2f{0.5f, 0.5f});
    const Rect Bounds = L.calculateBounds({0, 0, 100, 100});
    CAELUM_CHECK(Bounds == Rect{0, 0, 100, 100});

    L.setPreset(LayoutPreset::BottomRight);
    L.Size = {30, 20};
    const Rect BR = L.calculateBounds({0, 0, 100, 100});
    CAELUM_CHECK(Near(BR.X, 70) && Near(BR.Y, 80) && Near(BR.W, 30) && Near(BR.H, 20));
}

CAELUM_TEST(AnchorLayoutStretchAxis)
{
    // 拉伸轴用边距; 固定轴用位置/尺寸.
    Layout L;
    L.Anchor = {{0, 0}, {1, 0}};   // 水平拉伸, 垂直固定
    L.Pivot = {0, 0};
    L.Position = {0, 10};
    L.Size = {0, 20};
    L.StartMargin = {5, 0};
    L.EndMargin = {5, 0};
    const Rect B = L.calculateBounds({0, 0, 100, 100});
    CAELUM_CHECK(Near(B.X, 5) && Near(B.Y, 10) && Near(B.W, 90) && Near(B.H, 20));
}

} // namespace caelum::test
