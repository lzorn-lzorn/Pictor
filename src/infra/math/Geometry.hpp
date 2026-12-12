#pragma once

#include <cstdint>

#include "Vector.hpp"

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
};

} // namespace infra
