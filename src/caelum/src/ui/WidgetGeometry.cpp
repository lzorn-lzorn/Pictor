#include <caelum/ui/WidgetGeometry.hpp>

#include <caelum/Core/Error.hpp>

#include <cmath>

namespace caelum::ui {

Vec2f WidgetGeometry::AnchorPoint(Vec2f ParentOrigin, Vec2f ParentSize, Vec2f Anchor,
                                  Vec2f Position) noexcept
{
    return ParentOrigin + Anchor * ParentSize + Position;
}

Vec2f WidgetGeometry::OriginFromPivot(Vec2f PivotPoint, Vec2f PivotNormalized, Vec2f Size) noexcept
{
    return PivotPoint - PivotNormalized * Size;
}

Vec2f WidgetGeometry::PivotFromOrigin(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size) noexcept
{
    return Origin + PivotNormalized * Size;
}

Transform WidgetGeometry::Translation(Vec2f Offset) noexcept
{
    return {1, 0, 0, 1, Offset.X, Offset.Y};
}

Transform WidgetGeometry::Rotation(float AngleRadians) noexcept
{
    const float C = std::cos(AngleRadians), S = std::sin(AngleRadians);
    return {C, -S, S, C, 0, 0};
}

Transform WidgetGeometry::LocalToParent(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                        float Rotation) noexcept
{
    const float PivotX = PivotNormalized.X * Size.X;
    const float PivotY = PivotNormalized.Y * Size.Y;
    const float C = std::cos(Rotation), S = std::sin(Rotation);
    // M = T(origin) * T(pivot) * R * T(-pivot); 2x2 = R; 平移 = origin + pivot - R*pivot.
    return {C, -S, S, C,
            Origin.X + (1 - C) * PivotX + S * PivotY,
            Origin.Y - S * PivotX + (1 - C) * PivotY};
}

Transform WidgetGeometry::ComputeRenderTransform(Rect Bounds, RenderTransform const& RT) noexcept
{
    const float PivotX = RT.Pivot.X * Bounds.W;
    const float PivotY = RT.Pivot.Y * Bounds.H;
    const float C = std::cos(RT.Rotation), S = std::sin(RT.Rotation);
    const float XX = RT.Scale.X * C;
    const float XY = -RT.Scale.Y * S;
    const float YX = RT.Scale.X * S;
    const float YY = RT.Scale.Y * C;
    return {XX, XY, YX, YY,
            Bounds.X + RT.Translation.X + PivotX - (XX * PivotX + XY * PivotY),
            Bounds.Y + RT.Translation.Y + PivotY - (YX * PivotX + YY * PivotY)};
}

Transform WidgetGeometry::ParentToLocal(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                        float Rotation) noexcept
{
    return Invert(LocalToParent(Origin, PivotNormalized, Size, Rotation));
}

Transform WidgetGeometry::Invert(Transform const& T) noexcept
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
