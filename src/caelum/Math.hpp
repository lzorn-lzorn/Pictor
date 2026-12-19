// Math.hpp — 引擎无关数学层: infra/math 别名 + UI 专有类型.
//
// 统一原则(用户指示): 通用类型依赖 infra/math; 与 infra 语义冲突的部分
// 保留本模块实现:
//   * Vec2f/Point/Size  → infra::Vec2f(运算/分量访问/构造兼容);
//   * Color              → infra::LinearColor4D(线性 RGBA, 调制色语义一致);
//   * Rect               → 本模块自有(半开区间命中契约, 与 infra 闭区间
//                          语义冲突; 成员 W/H 保持既有写法);
//   * Transform          → 本模块自有(2x3 仿射, infra 无对应物);
//   * EdgeInsets         → 本模块自有(L/T/R/B 命名是值).
// 命名依据 devnote: 类型大驼峰、函数小驼峰、变量大驼峰无尾下划线.

#pragma once

#include <infra/math/Color.hpp>
#include <infra/math/Geometry.hpp>
#include <infra/math/Vector.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace caelum {

// ---- infra/math 别名(通用部分) ----
using Vec2f = infra::Vec2f;
using Point = infra::Vec2f;   // 点与向量同构, 语义区分靠命名
using Size = infra::Vec2f;
using Color = infra::LinearColor4D;

// ---- 轴对齐矩形(半开区间 [X, X+W) x [Y, Y+H); 命中契约, 与 infra 闭区间
//      语义冲突故保留本实现) ----
struct Rect
{
    float X{}, Y{}, W{}, H{};

    // 半开区间命中: 右/下边界不包含(相邻控件共享边不双命中).
    [[nodiscard]] constexpr bool contains(Point P) const noexcept
    {
        return P.x() >= X && P.y() >= Y && P.x() < X + W && P.y() < Y + H;
    }

    [[nodiscard]] constexpr Vec2f position() const noexcept { return {X, Y}; }
    [[nodiscard]] constexpr Vec2f sizeOf() const noexcept { return {W, H}; }

    friend constexpr bool operator==(Rect L, Rect R) noexcept
    {
        return L.X == R.X && L.Y == R.Y && L.W == R.W && L.H == R.H;
    }
    friend constexpr bool operator!=(Rect L, Rect R) noexcept { return !(L == R); }
};

// ---- 2x3 仿射变换(旋转+缩放+平移; 无透视; infra 无对应物) ----
struct Transform
{
    float XX{1}, XY{}, YX{}, YY{1}, TX{}, TY{};

    [[nodiscard]] Point transformPoint(Point P) const noexcept
    {
        return {XX * P.x() + XY * P.y() + TX, YX * P.x() + YY * P.y() + TY};
    }

    // this ∘ Local: 先应用 Local 再应用 this.
    [[nodiscard]] Transform compose(Transform const& Local) const noexcept
    {
        return {
            XX * Local.XX + XY * Local.YX,
            XX * Local.XY + XY * Local.YY,
            YX * Local.XX + YY * Local.YX,
            YX * Local.XY + YY * Local.YY,
            XX * Local.TX + XY * Local.TY + TX,
            YX * Local.TX + YY * Local.TY + TY,
        };
    }

    [[nodiscard]] constexpr bool isIdentity() const noexcept
    {
        return XX == 1 && XY == 0 && YX == 0 && YY == 1 && TX == 0 && TY == 0;
    }

    friend constexpr bool operator==(Transform const&, Transform const&) noexcept = default;
};

// ---- 边距/内边距(布局参数; UI 专有) ----
struct EdgeInsets
{
    float L{}, T{}, R{}, B{};

    [[nodiscard]] constexpr float horizontal() const noexcept { return L + R; }
    [[nodiscard]] constexpr float vertical() const noexcept { return T + B; }

    friend constexpr bool operator==(EdgeInsets const&, EdgeInsets const&) noexcept = default;
};

// ---- 辅助(infra 类型之上的可读封装) ----

// 二维距离平方(拖拽阈值判定等).
[[nodiscard]] constexpr float distanceSquared(Point A, Point B) noexcept
{
    return A.distanceSquared(B);
}

// 轴对齐矩形相交(半开区间; 无交返回空矩形).
[[nodiscard]] constexpr Rect intersect(Rect L, Rect R) noexcept
{
    const float X = L.X > R.X ? L.X : R.X;
    const float Y = L.Y > R.Y ? L.Y : R.Y;
    const float EndX = (L.X + L.W) < (R.X + R.W) ? (L.X + L.W) : (R.X + R.W);
    const float EndY = (L.Y + L.H) < (R.Y + R.H) ? (L.Y + L.H) : (R.Y + R.H);
    return {X, Y, EndX > X ? EndX - X : 0, EndY > Y ? EndY - Y : 0};
}

// 矩形经仿射变换后的轴对齐外接盒(旋转取保守 AABB, 供裁剪烘焙).
[[nodiscard]] inline Rect transformedBounds(Transform const& T, Rect R) noexcept
{
    const Point Corners[4] = {
        T.transformPoint({R.X, R.Y}),
        T.transformPoint({R.X + R.W, R.Y}),
        T.transformPoint({R.X + R.W, R.Y + R.H}),
        T.transformPoint({R.X, R.Y + R.H}),
    };
    float MinX = Corners[0].x(), MinY = Corners[0].y(), MaxX = Corners[0].x(), MaxY = Corners[0].y();
    for (Point P : Corners)
    {
        MinX = std::min(MinX, P.x());
        MinY = std::min(MinY, P.y());
        MaxX = std::max(MaxX, P.x());
        MaxY = std::max(MaxY, P.y());
    }
    return {MinX, MinY, MaxX - MinX, MaxY - MinY};
}

// 顶点色调制: 分量乘(透明度叠加走 A 乘法).
[[nodiscard]] constexpr Color multiply(Color L, Color R) noexcept
{
    return {L.r() * R.r(), L.g() * R.g(), L.b() * R.b(), L.a() * R.a()};
}

// 以系数调制透明度(透明度栈).
[[nodiscard]] constexpr Color withAlpha(Color C, float Alpha) noexcept
{
    return {C.r(), C.g(), C.b(), C.a() * Alpha};
}

} // namespace caelum
