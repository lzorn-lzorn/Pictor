#include <caelum/layout/WidgetGeometry.hpp>

#include <caelum/Error.hpp>

#include <cmath>

namespace caelum::ui {

Vec2f WidgetGeometry::anchorPoint(Vec2f ParentOrigin, Vec2f Parentsize, Vec2f Anchor,
                                  Vec2f Position) noexcept
{
    return ParentOrigin + Anchor * Parentsize + Position;
}

Vec2f WidgetGeometry::originFromPivot(Vec2f PivotPoint, Vec2f PivotNormalized, Vec2f Size) noexcept
{
    return PivotPoint - PivotNormalized * Size;
}

Vec2f WidgetGeometry::pivotFromOrigin(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size) noexcept
{
    return Origin + PivotNormalized * Size;
}

Transform WidgetGeometry::translation(Vec2f Offset) noexcept
{
    return {1, 0, 0, 1, Offset.x(), Offset.y()};
}

Transform WidgetGeometry::rotation(float AngleRadians) noexcept
{
    const float C = std::cos(AngleRadians), S = std::sin(AngleRadians);
    return {C, -S, S, C, 0, 0};
}

Transform WidgetGeometry::localToParent(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                        float Rotation) noexcept
{
    const float PivotX = PivotNormalized.x() * Size.x();
    const float PivotY = PivotNormalized.y() * Size.y();
    const float C = std::cos(Rotation), S = std::sin(Rotation);
    // M = T(origin) * T(pivot) * R * T(-pivot); 2x2 = R; 平移 = origin + pivot - R*pivot.
    return {C, -S, S, C,
            Origin.x() + (1 - C) * PivotX + S * PivotY,
            Origin.y() - S * PivotX + (1 - C) * PivotY};
}

Transform WidgetGeometry::computeRenderTransform(Rect Bounds, RenderTransform const& RT) noexcept
{
    const float PivotX = RT.Pivot.x() * Bounds.W;
    const float PivotY = RT.Pivot.y() * Bounds.H;
    const float C = std::cos(RT.Rotation), S = std::sin(RT.Rotation);
    const float XX = RT.Scale.x() * C;
    const float XY = -RT.Scale.y() * S;
    const float YX = RT.Scale.x() * S;
    const float YY = RT.Scale.y() * C;
    return {XX, XY, YX, YY,
            Bounds.X + RT.Translation.x() + PivotX - (XX * PivotX + XY * PivotY),
            Bounds.Y + RT.Translation.y() + PivotY - (YX * PivotX + YY * PivotY)};
}

Transform WidgetGeometry::parentToLocal(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                        float Rotation) noexcept
{
    return invert(localToParent(Origin, PivotNormalized, Size, Rotation));
}

Transform WidgetGeometry::invert(Transform const& T) noexcept
{
    // [XX XY; YX YY] 的逆 = [YY -XY; -YX XX] / det; 平移逆 = -A^-1 * T.
    const float Det = T.XX * T.YY - T.XY * T.YX;
    CAELUM_ASSERT(Det != 0, "Transform must be invertible");
    const float InvDet = Det != 0 ? 1.0f / Det : 0.0f;
    const float IXX = T.YY * InvDet;
    const float IXY = -T.XY * InvDet;
    const float IYX = -T.YX * InvDet;
    const float IYY = T.XX * InvDet;
    return {IXX, IXY, IYX, IYY, -(IXX * T.TX + IXY * T.TY),
            -(IYX * T.TX + IYY * T.TY)};
}

} // namespace caelum::ui
