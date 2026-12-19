// Color.hpp — RGBA 线性浮点颜色(参考实现 Color 的直译).

#pragma once

namespace caelum {

struct Color
{
    float R{}, G{}, B{}, A{1.0f};

    friend constexpr bool operator==(Color const&, Color const&) noexcept = default;
};

// 顶点色调制: 组件乘(透明度叠加走 A 乘法).
[[nodiscard]] constexpr Color Multiply(Color L, Color R) noexcept
{
    return {L.R * R.R, L.G * R.G, L.B * R.B, L.A * R.A};
}

// 以系数调制透明度(透明度栈).
[[nodiscard]] constexpr Color WithAlpha(Color C, float Alpha) noexcept
{
    C.A *= Alpha;
    return C;
}

} // namespace caelum
