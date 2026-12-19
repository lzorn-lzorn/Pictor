// Math.hpp — 引擎无关的 2D 数学最小集: 向量/点/尺寸/矩形/2x3 仿射变换.
//
// 与参考实现(UIPoint/UIRect/UITransform)一一对应, 命名收敛为
// Vec2f/Point/Size/Rect/Transform, 全部值语义、平凡拷贝.

#pragma once

#include <cmath>
#include <cstdint>

namespace caelum {

// ---- 二维向量(布局计算用) ----
struct Vec2f
{
    float X{}, Y{};

    [[nodiscard]] constexpr float x() const noexcept { return X; }
    [[nodiscard]] constexpr float y() const noexcept { return Y; }
    constexpr float& x() noexcept { return X; }
    constexpr float& y() noexcept { return Y; }

    friend constexpr Vec2f operator+(Vec2f L, Vec2f R) noexcept { return {L.X + R.X, L.Y + R.Y}; }
    friend constexpr Vec2f operator-(Vec2f L, Vec2f R) noexcept { return {L.X - R.X, L.Y - R.Y}; }
    friend constexpr Vec2f operator*(Vec2f V, float S) noexcept { return {V.X * S, V.Y * S}; }
    friend constexpr Vec2f operator*(float S, Vec2f V) noexcept { return {V.X * S, V.Y * S}; }
    friend constexpr Vec2f operator/(Vec2f V, float S) noexcept { return {V.X / S, V.Y / S}; }
    // 分量乘(锚点/轴心归一化计算).
    friend constexpr Vec2f operator*(Vec2f L, Vec2f R) noexcept { return {L.X * R.X, L.Y * R.Y}; }
    friend constexpr bool operator==(Vec2f L, Vec2f R) noexcept { return L.X == R.X && L.Y == R.Y; }
    friend constexpr bool operator!=(Vec2f L, Vec2f R) noexcept { return !(L == R); }
};

// ---- 点(窗口/局部坐标; 与向量区分语义) ----
struct Point
{
    float X{}, Y{};

    friend constexpr Point operator+(Point P, Vec2f V) noexcept { return {P.X + V.X, P.Y + V.Y}; }
    friend constexpr Point operator-(Point P, Vec2f V) noexcept { return {P.X - V.X, P.Y - V.Y}; }
    friend constexpr Vec2f operator-(Point L, Point R) noexcept { return {L.X - R.X, L.Y - R.Y}; }
    friend constexpr bool operator==(Point L, Point R) noexcept { return L.X == R.X && L.Y == R.Y; }
    friend constexpr bool operator!=(Point L, Point R) noexcept { return !(L == R); }
};

// ---- 尺寸(逻辑点) ----
struct Size
{
    float W{}, H{};

    [[nodiscard]] constexpr float Width() const noexcept { return W; }
    [[nodiscard]] constexpr float Height() const noexcept { return H; }
    constexpr float& Width() noexcept { return W; }
    constexpr float& Height() noexcept { return H; }

    friend constexpr bool operator==(Size L, Size R) noexcept { return L.W == R.W && L.H == R.H; }
    friend constexpr bool operator!=(Size L, Size R) noexcept { return !(L == R); }
};

// ---- 轴对齐矩形(半开区间 [X, X+W) 命中判定, 与参考实现一致) ----
struct Rect
{
    float X{}, Y{}, W{}, H{};

    [[nodiscard]] constexpr Vec2f Position() const noexcept { return {X, Y}; }
    [[nodiscard]] constexpr Vec2f SizeOf() const noexcept { return {W, H}; }

    // 半开区间命中: 右下边界不包含.
    [[nodiscard]] constexpr bool Contains(Point P) const noexcept
    {
        return P.X >= X && P.Y >= Y && P.X < X + W && P.Y < Y + H;
    }

    friend constexpr bool operator==(Rect L, Rect R) noexcept
    {
        return L.X == R.X && L.Y == R.Y && L.W == R.W && L.H == R.H;
    }
    friend constexpr bool operator!=(Rect L, Rect R) noexcept { return !(L == R); }
};

// ---- 2x3 仿射变换(旋转+缩放+平移; 无透视) ----
struct Transform
{
    float XX{1}, XY{}, YX{}, YY{1}, TX{}, TY{};

    [[nodiscard]] Point TransformPoint(Point P) const noexcept
    {
        return {XX * P.X + XY * P.Y + TX, YX * P.X + YY * P.Y + TY};
    }

    // this ∘ Local: 先应用 Local 再应用 this.
    [[nodiscard]] Transform Compose(Transform const& Local) const noexcept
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

    [[nodiscard]] constexpr bool IsIdentity() const noexcept
    {
        return XX == 1 && XY == 0 && YX == 0 && YY == 1 && TX == 0 && TY == 0;
    }

    friend constexpr bool operator==(Transform const&, Transform const&) noexcept = default;
};

// ---- 边距/内边距(布局参数; 按轴求和) ----
struct EdgeInsets
{
    float L{}, T{}, R{}, B{};

    [[nodiscard]] constexpr float Horizontal() const noexcept { return L + R; }
    [[nodiscard]] constexpr float Vertical() const noexcept { return T + B; }

    friend constexpr bool operator==(EdgeInsets const&, EdgeInsets const&) noexcept = default;
};

// ---- 二维距离平方(拖拽阈值判定等) ----
[[nodiscard]] constexpr float DistanceSquared(Point A, Point B) noexcept
{
    const float Dx = A.X - B.X, Dy = A.Y - B.Y;
    return Dx * Dx + Dy * Dy;
}

// ---- 轴对齐矩形相交(半开区间; 无交返回 false) ----
[[nodiscard]] constexpr Rect Intersect(Rect L, Rect R) noexcept
{
    const float X = L.X > R.X ? L.X : R.X;
    const float Y = L.Y > R.Y ? L.Y : R.Y;
    const float EndX = (L.X + L.W) < (R.X + R.W) ? (L.X + L.W) : (R.X + R.W);
    const float EndY = (L.Y + L.H) < (R.Y + R.H) ? (L.Y + L.H) : (R.Y + R.H);
    return {X, Y, EndX > X ? EndX - X : 0, EndY > Y ? EndY - Y : 0};
}

// ---- 矩形经仿射变换后的轴对齐外接盒(旋转取保守 AABB, 供裁剪烘焙 §4.3) ----
[[nodiscard]] inline Rect TransformedBounds(Transform const& T, Rect R) noexcept
{
    const Point Corners[4] = {
        T.TransformPoint({R.X, R.Y}),
        T.TransformPoint({R.X + R.W, R.Y}),
        T.TransformPoint({R.X + R.W, R.Y + R.H}),
        T.TransformPoint({R.X, R.Y + R.H}),
    };
    float MinX = Corners[0].X, MinY = Corners[0].Y, MaxX = Corners[0].X, MaxY = Corners[0].Y;
    for (Point P : Corners)
    {
        MinX = MinX < P.X ? MinX : P.X;
        MinY = MinY < P.Y ? MinY : P.Y;
        MaxX = MaxX > P.X ? MaxX : P.X;
        MaxY = MaxY > P.Y ? MaxY : P.Y;
    }
    return {MinX, MinY, MaxX - MinX, MaxY - MinY};
}

} // namespace caelum
