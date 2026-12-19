// WidgetGeometry.hpp — 锚点-轴心模型的几何封装(参考实现 WidgetGeometry 的直译).
//
// 全部为无状态静态方法; 约定: 角度用弧度、逆时针为正; Pivot 用归一化
// (0..1); 坐标与尺寸用逻辑单位.

#pragma once

#include <caelum/ui/DrawList.hpp>

namespace caelum::ui {

class WidgetGeometry
{
public:
    WidgetGeometry() = delete;

    // 轴心在父坐标系的落点 = parentOrigin + anchor * parentSize + position.
    static Vec2f AnchorPoint(Vec2f ParentOrigin, Vec2f ParentSize, Vec2f Anchor,
                             Vec2f Position) noexcept;

    // 未旋转矩形原点 = 轴心 - pivot * size.
    static Vec2f OriginFromPivot(Vec2f PivotPoint, Vec2f PivotNormalized, Vec2f Size) noexcept;

    // 轴心 = 原点 + pivot * size.
    static Vec2f PivotFromOrigin(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size) noexcept;

    static Transform Translation(Vec2f Offset) noexcept;
    static Transform Rotation(float AngleRadians) noexcept;

    // 局部 -> 父: T(origin) * T(pivot*size) * R * T(-pivot*size); 旋转绕轴心.
    static Transform LocalToParent(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                   float Rotation) noexcept;

    // 渲染变换矩阵: T(bounds) * T(translation) * T(pivot) * R * S * T(-pivot).
    // @note 命名为 ComputeRenderTransform 以避免与方法名遮蔽类型名 RenderTransform.
    static Transform ComputeRenderTransform(Rect Bounds, RenderTransform const& RT) noexcept;

    // 父 -> 局部: LocalToParent 的逆.
    static Transform ParentToLocal(Vec2f Origin, Vec2f PivotNormalized, Vec2f Size,
                                   float Rotation) noexcept;

    // 2x2 仿射矩阵求逆(仅可逆的旋转+缩放+平移; det 为零返回原矩阵, Debug 断言).
    static Transform Invert(Transform const& Transform_) noexcept;
};

} // namespace caelum::ui
