#pragma once

//
// Geometry.hpp — 几何基元与求交
//
// 类型: Rectangle(整数矩形) / Rect(浮点矩形) / Ray / Plane / Sphere / AABB /
//       Triangle / Frustum
// 约定:
//   * Rectangle 为半开区间 [X, X+Width) x [Y, Y+Height)(整数像素语义);
//   * Rect 为闭区间 [X, X+Width] x [Y, Y+Height](浮点几何语义);
//   * 射线求交返回的 t 以 Ray::Direction 的长度为单位(方向单位化时 t 即距离);
//     无交点返回 nullopt; 射线起点在几何体内部时约定返回 0(Sphere)或 0 交点
//     (Plane/Triangle/AABB, 见各函数注释);
//   * Frustum 平面法线朝内: 点位于体内 ⇔ 所有平面 signedDistance >= 0。
//

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "Matrix.hpp"
#include "Vector.hpp"

// std::abs(float) 的 constexpr 化是 C++23 特性(__cpp_lib_constexpr_cmath);
// C++20 目标(如 PlatformOs)下使用它的函数不能标记 constexpr(MSVC C3615)。
// 用特性测试宏按语言模式开关, C++23 目标保持原 constexpr 语义不变。
#if defined(__cpp_lib_constexpr_cmath) && __cpp_lib_constexpr_cmath >= 202306L
#define PICTR_GEOM_ABS_CONSTEXPR constexpr
#else
#define PICTR_GEOM_ABS_CONSTEXPR
#endif

namespace infra
{

/**
 * @brief 轴对齐的整数矩形
 * @note 半开区间: [X, X+Width) x [Y, Y+Height)
 */
struct Rectangle
{
    int32_t X = 0;
    int32_t Y = 0;
    int32_t Width = 0;
    int32_t Height = 0;

    constexpr Rectangle() noexcept = default;

    constexpr Rectangle(int32_t InX, int32_t InY, int32_t InWidth, int32_t InHeight) noexcept
        : X(InX), Y(InY), Width(InWidth), Height(InHeight)
    {
    }

    /**
     * @brief 判断点是否在矩形内(含左/下边界, 不含右/上边界)
     * @param Point 待判断点
     */
    [[nodiscard]] constexpr bool contains(Vec2i const& Point) const noexcept
    {
        return contains(Point.x(), Point.y());
    }

    /**
     * @brief 判断点是否在矩形内(含左/下边界, 不含右/上边界)
     * @param PointX 点 x 坐标
     * @param PointY 点 y 坐标
     */
    [[nodiscard]] constexpr bool contains(int32_t PointX, int32_t PointY) const noexcept
    {
        // 区间端点用宽类型计算: X + Width 在 int32_t 域内直接相加, 靠近上界的
        // 合法起点 + 正宽度会触发有符号溢出(UB); int64_t 域内恒可表示.
        return PointX >= X
            && static_cast<int64_t>(PointX) < static_cast<int64_t>(X) + Width
            && PointY >= Y
            && static_cast<int64_t>(PointY) < static_cast<int64_t>(Y) + Height;
    }

    /**
     * @brief 是否包含另一矩形(半开区间语义, 边界重合视为包含)
     */
    [[nodiscard]] constexpr bool contains(Rectangle const& Other) const noexcept
    {
        if (Other.isEmpty()) {
            return isEmpty() || (Other.X >= X && Other.Y >= Y);
        }
        return Other.X >= X
            && static_cast<int64_t>(Other.X) + Other.Width <= static_cast<int64_t>(X) + Width
            && Other.Y >= Y
            && static_cast<int64_t>(Other.Y) + Other.Height <= static_cast<int64_t>(Y) + Height;
    }

    /**
     * @brief 是否为空(宽度或高度 <= 0)
     */
    [[nodiscard]] constexpr bool isEmpty() const noexcept
    {
        return Width <= 0 || Height <= 0;
    }

    /**
     * @brief 面积(空矩形返回 0; int64 域内计算, 防溢出)
     */
    [[nodiscard]] constexpr int64_t area() const noexcept
    {
        return isEmpty() ? 0 : static_cast<int64_t>(Width) * Height;
    }

    /**
     * @brief 是否与另一矩形相交(含边界接触)
     */
    [[nodiscard]] constexpr bool intersects(Rectangle const& Other) const noexcept
    {
        if (isEmpty() || Other.isEmpty()) {
            return false;
        }
        return static_cast<int64_t>(X) < static_cast<int64_t>(Other.X) + Other.Width
            && static_cast<int64_t>(Other.X) < static_cast<int64_t>(X) + Width
            && static_cast<int64_t>(Y) < static_cast<int64_t>(Other.Y) + Other.Height
            && static_cast<int64_t>(Other.Y) < static_cast<int64_t>(Y) + Height;
    }

    /**
     * @brief 交集(不相交时返回空矩形); 空矩形按 {X, Y, 0, 0} 处理
     */
    [[nodiscard]] constexpr Rectangle intersection(Rectangle const& Other) const noexcept
    {
        if (isEmpty()) {
            return Rectangle {X, Y, 0, 0};
        }
        if (Other.isEmpty()) {
            return Rectangle {Other.X, Other.Y, 0, 0};
        }
        int32_t const Left = (std::max)(X, Other.X);
        int32_t const Top = (std::max)(Y, Other.Y);
        int64_t const Right = (std::min)(static_cast<int64_t>(X) + Width,
                                         static_cast<int64_t>(Other.X) + Other.Width);
        int64_t const Bottom = (std::min)(static_cast<int64_t>(Y) + Height,
                                          static_cast<int64_t>(Other.Y) + Other.Height);
        if (Right <= Left || Bottom <= Top) {
            return Rectangle {Left, Top, 0, 0};
        }
        return Rectangle {Left, Top, static_cast<int32_t>(Right - Left),
                          static_cast<int32_t>(Bottom - Top)};
    }

    /**
     * @brief 并集(最小包围矩形); 空矩形忽略
     */
    [[nodiscard]] constexpr Rectangle united(Rectangle const& Other) const noexcept
    {
        if (isEmpty()) {
            return Other;
        }
        if (Other.isEmpty()) {
            return *this;
        }
        int32_t const Left = (std::min)(X, Other.X);
        int32_t const Top = (std::min)(Y, Other.Y);
        int64_t const Right = (std::max)(static_cast<int64_t>(X) + Width,
                                         static_cast<int64_t>(Other.X) + Other.Width);
        int64_t const Bottom = (std::max)(static_cast<int64_t>(Y) + Height,
                                          static_cast<int64_t>(Other.Y) + Other.Height);
        return Rectangle {Left, Top, static_cast<int32_t>(Right - Left),
                          static_cast<int32_t>(Bottom - Top)};
    }

    /**
     * @brief 各边向外扩展 Amount 像素(负值收缩, 可能变空); 结果宽度钳位到 int32 上限
     */
    [[nodiscard]] constexpr Rectangle inflate(int32_t Amount) const noexcept
    {
        if (isEmpty()) {
            return *this;
        }
        int64_t const NewWidth = static_cast<int64_t>(Width) + 2 * static_cast<int64_t>(Amount);
        int64_t const NewHeight = static_cast<int64_t>(Height) + 2 * static_cast<int64_t>(Amount);
        auto ClampDimension = [](int64_t Value) {
            constexpr int64_t Max = std::numeric_limits<int32_t>::max();
            return Value > Max ? static_cast<int32_t>(Max) : (Value < 0 ? 0 : static_cast<int32_t>(Value));
        };
        return Rectangle {X - Amount, Y - Amount, ClampDimension(NewWidth), ClampDimension(NewHeight)};
    }

    [[nodiscard]] constexpr bool operator==(Rectangle const& Other) const noexcept = default;
};

/**
 * @brief 轴对齐的浮点矩形(闭区间语义)
 */
struct Rect
{
    float X = 0.0f;
    float Y = 0.0f;
    float Width = 0.0f;
    float Height = 0.0f;

    constexpr Rect() noexcept = default;

    constexpr Rect(float InX, float InY, float InWidth, float InHeight) noexcept
        : X(InX), Y(InY), Width(InWidth), Height(InHeight)
    {
    }

    [[nodiscard]] constexpr bool contains(Vec2f const& Point) const noexcept
    {
        return Point.x() >= X && Point.x() <= X + Width && Point.y() >= Y && Point.y() <= Y + Height;
    }

    [[nodiscard]] constexpr bool contains(Rect const& Other) const noexcept
    {
        return Other.X >= X && Other.X + Other.Width <= X + Width
            && Other.Y >= Y && Other.Y + Other.Height <= Y + Height;
    }

    [[nodiscard]] constexpr bool isEmpty() const noexcept
    {
        return Width <= 0.0f || Height <= 0.0f;
    }

    [[nodiscard]] constexpr float area() const noexcept
    {
        return isEmpty() ? 0.0f : Width * Height;
    }

    [[nodiscard]] constexpr bool intersects(Rect const& Other) const noexcept
    {
        return !isEmpty() && !Other.isEmpty()
            && X <= Other.X + Other.Width && Other.X <= X + Width
            && Y <= Other.Y + Other.Height && Other.Y <= Y + Height;
    }

    [[nodiscard]] constexpr Rect intersection(Rect const& Other) const noexcept
    {
        if (isEmpty() || Other.isEmpty()) {
            return Rect {X, Y, 0.0f, 0.0f};
        }
        float const Left = (std::max)(X, Other.X);
        float const Top = (std::max)(Y, Other.Y);
        float const Right = (std::min)(X + Width, Other.X + Other.Width);
        float const Bottom = (std::min)(Y + Height, Other.Y + Other.Height);
        if (Right <= Left || Bottom <= Top) {
            return Rect {Left, Top, 0.0f, 0.0f};
        }
        return Rect {Left, Top, Right - Left, Bottom - Top};
    }

    [[nodiscard]] constexpr Rect united(Rect const& Other) const noexcept
    {
        if (isEmpty()) {
            return Other;
        }
        if (Other.isEmpty()) {
            return *this;
        }
        float const Left = (std::min)(X, Other.X);
        float const Top = (std::min)(Y, Other.Y);
        float const Right = (std::max)(X + Width, Other.X + Other.Width);
        float const Bottom = (std::max)(Y + Height, Other.Y + Other.Height);
        return Rect {Left, Top, Right - Left, Bottom - Top};
    }

    [[nodiscard]] constexpr Rect inflate(float Amount) const noexcept
    {
        return Rect {X - Amount, Y - Amount, Width + 2.0f * Amount, Height + 2.0f * Amount};
    }

    [[nodiscard]] constexpr bool operator==(Rect const& Other) const noexcept = default;
};

/**
 * @brief 射线: P(t) = Origin + Direction * t
 * @note 求交返回的 t 以 Direction 的长度为单位(方向单位化时 t 即距离)
 */
struct Ray
{
    Vec3f Origin {};
    Vec3f Direction {0.0f, 0.0f, -1.0f};

    constexpr Ray() noexcept = default;

    constexpr Ray(Vec3f const& InOrigin, Vec3f const& InDirection) noexcept
        : Origin(InOrigin), Direction(InDirection)
    {
    }

    [[nodiscard]] constexpr Vec3f getPoint(float T) const noexcept
    {
        return Origin + Direction * T;
    }
};

/**
 * @brief 平面: dot(Normal, P) + D = 0
 * @note Normal 通常为单位法线; signedDistance 正值 = 法线一侧
 */
struct Plane
{
    Vec3f Normal {0.0f, 0.0f, 1.0f};
    float D = 0.0f;

    constexpr Plane() noexcept = default;

    constexpr Plane(Vec3f const& InNormal, float InD) noexcept
        : Normal(InNormal), D(InD)
    {
    }

    /**
     * @brief 由法线与平面上一点构造(法线内部归一化)
     */
    static Plane fromPointNormal(Vec3f const& Point, Vec3f const& InNormal) noexcept
    {
        Vec3f const N = InNormal.normalized();
        return Plane(N, -N.dot(Point));
    }

    /**
     * @brief 由不共线三点构造(法线方向遵循右手定则: cross(B-A, C-A))
     */
    static Plane fromPoints(Vec3f const& A, Vec3f const& B, Vec3f const& C) noexcept
    {
        Vec3f const N = Vec3f::cross(B - A, C - A).normalized();
        return Plane(N, -N.dot(A));
    }

    /**
     * @brief 有符号距离(正值 = 法线一侧)
     */
    [[nodiscard]] constexpr float signedDistance(Vec3f const& Point) const noexcept
    {
        return Normal.dot(Point) + D;
    }

    /**
     * @brief 归一化(法线单位化, D 同步缩放)
     */
    void normalize() noexcept
    {
        float const Length = Normal.length();
        if (Length > Epsilon) {
            Normal /= Length;
            D /= Length;
        }
    }

    /**
     * @brief 射线与平面求交(平面无正反面: 任何前进方向均可命中)
     * @return 交点参数 t; 平行或交点在射线起点后方时无交点
     */
    [[nodiscard]] PICTR_GEOM_ABS_CONSTEXPR std::optional<float> raycast(Ray const& RayIn) const noexcept
    {
        float const Denominator = Normal.dot(RayIn.Direction);
        if (std::abs(Denominator) <= Epsilon) {
            return std::nullopt;
        }
        float const T = -signedDistance(RayIn.Origin) / Denominator;
        if (T < 0.0f) {
            return std::nullopt;
        }
        return T;
    }
};

/**
 * @brief 球
 */
struct Sphere
{
    Vec3f Center {};
    float Radius = 0.0f;

    constexpr Sphere() noexcept = default;

    constexpr Sphere(Vec3f const& InCenter, float InRadius) noexcept
        : Center(InCenter), Radius(InRadius)
    {
    }

    [[nodiscard]] constexpr bool contains(Vec3f const& Point) const noexcept
    {
        return Center.distanceSquared(Point) <= Radius * Radius;
    }

    /**
     * @brief 射线求交(取最近非负交点)
     * @return 交点参数 t; 射线起点在球内时返回 0; 无交点返回 nullopt
     */
    [[nodiscard]] std::optional<float> raycast(Ray const& RayIn) const noexcept
    {
        Vec3f const Offset = RayIn.Origin - Center;
        float const B = Offset.dot(RayIn.Direction);
        float const C = Offset.lengthSquared() - Radius * Radius;
        if (C <= 0.0f) {
            return 0.0f; // 起点在球内
        }
        float const Discriminant = B * B - C * RayIn.Direction.lengthSquared();
        if (Discriminant < 0.0f) {
            return std::nullopt;
        }
        float const LengthSquared = RayIn.Direction.lengthSquared();
        float const SqrtDiscriminant = std::sqrt(Discriminant);
        float const T0 = (-B - SqrtDiscriminant) / LengthSquared;
        if (T0 >= 0.0f) {
            return T0;
        }
        float const T1 = (-B + SqrtDiscriminant) / LengthSquared;
        if (T1 >= 0.0f) {
            return T1;
        }
        return std::nullopt;
    }

    [[nodiscard]] constexpr bool intersects(Sphere const& Other) const noexcept
    {
        float const Sum = Radius + Other.Radius;
        return Center.distanceSquared(Other.Center) <= Sum * Sum;
    }
};

/**
 * @brief 轴对齐包围盒(浮点, 闭区间 [Min, Max])
 */
struct AABB
{
    Vec3f Min {};
    Vec3f Max {};

    constexpr AABB() noexcept = default;

    constexpr AABB(Vec3f const& InMin, Vec3f const& InMax) noexcept
        : Min(InMin), Max(InMax)
    {
    }

    static constexpr AABB fromMinMax(Vec3f const& InMin, Vec3f const& InMax) noexcept
    {
        return AABB(InMin, InMax);
    }

    static constexpr AABB fromCenterExtents(Vec3f const& Center, Vec3f const& Extents) noexcept
    {
        return AABB(Center - Extents, Center + Extents);
    }

    [[nodiscard]] constexpr Vec3f center() const noexcept
    {
        return (Min + Max) * 0.5f;
    }

    [[nodiscard]] constexpr Vec3f extents() const noexcept
    {
        return (Max - Min) * 0.5f;
    }

    [[nodiscard]] constexpr Vec3f size() const noexcept
    {
        return Max - Min;
    }

    [[nodiscard]] constexpr bool contains(Vec3f const& Point) const noexcept
    {
        return Point.x() >= Min.x() && Point.x() <= Max.x()
            && Point.y() >= Min.y() && Point.y() <= Max.y()
            && Point.z() >= Min.z() && Point.z() <= Max.z();
    }

    [[nodiscard]] constexpr bool intersects(AABB const& Other) const noexcept
    {
        return Min.x() <= Other.Max.x() && Other.Min.x() <= Max.x()
            && Min.y() <= Other.Max.y() && Other.Min.y() <= Max.y()
            && Min.z() <= Other.Max.z() && Other.Min.z() <= Max.z();
    }

    /**
     * @brief 射线求交(slab 法)
     * @return 最近交点参数 t(射线起点在盒内时 t = 0 视为命中)
     */
    [[nodiscard]] PICTR_GEOM_ABS_CONSTEXPR std::optional<float> raycast(Ray const& RayIn) const noexcept
    {
        float TMin = 0.0f;
        float TMax = Infinity<float>;
        for (size_t Axis = 0; Axis < 3; ++Axis) {
            float const Origin = RayIn.Origin[Axis];
            float const Direction = RayIn.Direction[Axis];
            if (std::abs(Direction) <= Epsilon) {
                // 平行于该轴: 必须在板间, 否则无交点
                if (Origin < Min[Axis] || Origin > Max[Axis]) {
                    return std::nullopt;
                }
                continue;
            }
            float const InverseDirection = 1.0f / Direction;
            float T0 = (Min[Axis] - Origin) * InverseDirection;
            float T1 = (Max[Axis] - Origin) * InverseDirection;
            if (T0 > T1) {
                std::swap(T0, T1);
            }
            TMin = (std::max)(TMin, T0);
            TMax = (std::min)(TMax, T1);
            if (TMin > TMax) {
                return std::nullopt;
            }
        }
        return TMin;
    }

    /**
     * @brief 并集(扩展以包含点)
     */
    [[nodiscard]] constexpr AABB expanded(Vec3f const& Point) const noexcept
    {
        return AABB(componentMin(Min, Point), componentMax(Max, Point));
    }

    [[nodiscard]] constexpr AABB united(AABB const& Other) const noexcept
    {
        return AABB(componentMin(Min, Other.Min), componentMax(Max, Other.Max));
    }

    /**
     * @brief 变换后的包围盒(取 8 角点变换后的新 AABB, 保守正确)
     */
    [[nodiscard]] AABB transformed(Mat4f const& Matrix4) const noexcept
    {
        AABB Result {};
        bool First = true;
        for (int Corner = 0; Corner < 8; ++Corner) {
            Vec3f const Point {
                (Corner & 1) ? Max.x() : Min.x(),
                (Corner & 2) ? Max.y() : Min.y(),
                (Corner & 4) ? Max.z() : Min.z(),
            };
            Vec3f const Transformed = Matrix4.transformPoint(Point);
            if (First) {
                Result = AABB(Transformed, Transformed);
                First = false;
            }
            else {
                Result.Min = componentMin(Result.Min, Transformed);
                Result.Max = componentMax(Result.Max, Transformed);
            }
        }
        return Result;
    }

    [[nodiscard]] constexpr bool operator==(AABB const& Other) const noexcept = default;
};

/**
 * @brief 三角形
 */
struct Triangle
{
    Vec3f A {};
    Vec3f B {};
    Vec3f C {};

    constexpr Triangle() noexcept = default;

    constexpr Triangle(Vec3f const& InA, Vec3f const& InB, Vec3f const& InC) noexcept
        : A(InA), B(InB), C(InC)
    {
    }

    /**
     * @brief 面积
     */
    [[nodiscard]] constexpr float area() const noexcept
    {
        return 0.5f * Vec3f::cross(B - A, C - A).length();
    }

    /**
     * @brief 面法线(未归一化; 方向遵循顶点绕序右手定则)
     */
    [[nodiscard]] constexpr Vec3f normal() const noexcept
    {
        return Vec3f::cross(B - A, C - A);
    }

    /**
     * @brief 重心坐标: P = (1-u-v)·A + u·B + v·C
     */
    PICTR_GEOM_ABS_CONSTEXPR void barycentric(Vec3f const& Point, float& U, float& V) const noexcept
    {
        Vec3f const V0 = B - A;
        Vec3f const V1 = C - A;
        Vec3f const V2 = Point - A;
        float const D00 = V0.dot(V0);
        float const D01 = V0.dot(V1);
        float const D11 = V1.dot(V1);
        float const D20 = V2.dot(V0);
        float const D21 = V2.dot(V1);
        float const Denominator = D00 * D11 - D01 * D01;
        if (std::abs(Denominator) <= EpsilonSquared) {
            U = V = 0.0f;
            return;
        }
        V = (D11 * D20 - D01 * D21) / Denominator;
        U = (D00 * D21 - D01 * D20) / Denominator;
    }

    /**
     * @brief 射线求交(Möller–Trumbore)
     * @param RayIn 射线
     * @param CullBackfaces true 时仅与正面(逆时针绕序)求交
     * @return 命中信息: t 为交点参数, U/V 为重心坐标(B/C 权重); 未命中返回 nullopt
     */
    [[nodiscard]] std::optional<Vec3f> raycast(Ray const& RayIn, bool CullBackfaces = false) const noexcept
    {
        Vec3f const Edge1 = B - A;
        Vec3f const Edge2 = C - A;
        Vec3f const P = Vec3f::cross(RayIn.Direction, Edge2);
        float const Det = Edge1.dot(P);
        if (CullBackfaces) {
            if (Det <= Epsilon) {
                return std::nullopt;
            }
        }
        else if (std::abs(Det) <= Epsilon) {
            return std::nullopt;
        }
        float const InverseDet = 1.0f / Det;
        Vec3f const T = RayIn.Origin - A;
        float const U = T.dot(P) * InverseDet;
        if (U < 0.0f || U > 1.0f) {
            return std::nullopt;
        }
        Vec3f const Q = Vec3f::cross(T, Edge1);
        float const V = RayIn.Direction.dot(Q) * InverseDet;
        if (V < 0.0f || U + V > 1.0f) {
            return std::nullopt;
        }
        float const Distance = Edge2.dot(Q) * InverseDet;
        if (Distance < 0.0f) {
            return std::nullopt;
        }
        return Vec3f(Distance, U, V);
    }
};

/**
 * @brief 视锥体(6 平面; 法线朝内: 体内点对所有平面 signedDistance >= 0)
 */
struct Frustum
{
    std::array<Plane, 6> Planes {};

    /**
     * @brief 从裁剪矩阵提取(Gribb-Hartmann, 支持透视/正交与反向 Z)
     * @param ClipMatrix 投影矩阵或投影*视图矩阵
     */
    static Frustum extractFromMatrix(Mat4f const& ClipMatrix) noexcept
    {
        auto Row = [&](size_t Index) {
            return Vec4f(ClipMatrix[Index][0], ClipMatrix[Index][1],
                         ClipMatrix[Index][2], ClipMatrix[Index][3]);
        };
        Vec4f const R0 = Row(0);
        Vec4f const R1 = Row(1);
        Vec4f const R2 = Row(2);
        Vec4f const R3 = Row(3);
        Frustum Result;
        // 体内点满足: row3+row0, row3-row0, row3+row1, row3-row1, row2, row3-row2 与点的
        // 点积 >= 0(Vulkan 深度 [0,1] 约定; 法线朝内)
        Result.Planes[0] = Plane(Vec3f(R3.x() + R0.x(), R3.y() + R0.y(), R3.z() + R0.z()), R3.w() + R0.w());
        Result.Planes[1] = Plane(Vec3f(R3.x() - R0.x(), R3.y() - R0.y(), R3.z() - R0.z()), R3.w() - R0.w());
        Result.Planes[2] = Plane(Vec3f(R3.x() + R1.x(), R3.y() + R1.y(), R3.z() + R1.z()), R3.w() + R1.w());
        Result.Planes[3] = Plane(Vec3f(R3.x() - R1.x(), R3.y() - R1.y(), R3.z() - R1.z()), R3.w() - R1.w());
        Result.Planes[4] = Plane(Vec3f(R2.x(), R2.y(), R2.z()), R2.w());
        Result.Planes[5] = Plane(Vec3f(R3.x() - R2.x(), R3.y() - R2.y(), R3.z() - R2.z()), R3.w() - R2.w());
        for (Plane& Plane6 : Result.Planes) {
            Plane6.normalize();
        }
        return Result;
    }

    /**
     * @brief 点是否在体内(含边界)
     */
    [[nodiscard]] bool contains(Vec3f const& Point) const noexcept
    {
        for (Plane const& Plane6 : Planes) {
            if (Plane6.signedDistance(Point) < 0.0f) {
                return false;
            }
        }
        return true;
    }

    /**
     * @brief AABB 与视锥体是否相交(正顶点测试)
     */
    [[nodiscard]] bool intersects(AABB const& Box) const noexcept
    {
        for (Plane const& Plane6 : Planes) {
            // 每平面取 AABB 上沿法线最正的顶点; 其距离 < 0 则整个盒在外
            Vec3f const PositiveVertex {
                Plane6.Normal.x() >= 0.0f ? Box.Max.x() : Box.Min.x(),
                Plane6.Normal.y() >= 0.0f ? Box.Max.y() : Box.Min.y(),
                Plane6.Normal.z() >= 0.0f ? Box.Max.z() : Box.Min.z(),
            };
            if (Plane6.signedDistance(PositiveVertex) < 0.0f) {
                return false;
            }
        }
        return true;
    }

    /**
     * @brief 球与视锥体是否相交
     */
    [[nodiscard]] bool intersects(Sphere const& SphereIn) const noexcept
    {
        for (Plane const& Plane6 : Planes) {
            if (Plane6.signedDistance(SphereIn.Center) < -SphereIn.Radius) {
                return false;
            }
        }
        return true;
    }
};

} // namespace infra

#undef PICTR_GEOM_ABS_CONSTEXPR
