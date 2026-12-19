#pragma once
// ============================================================================
// UIShaderLayout.hpp — ui_rect 着色器的 C++/HLSL 布局契约
// ============================================================================

#include <array>
#include <cstdint>

namespace pictor::mirfak::ui {

/** @brief UI 视口 UBO(set0/binding0): 64 字节(正交投影, 列主序)。 */
struct UIViewportUniforms
{
    std::array<float, 16> Projection{};
};
static_assert(sizeof(UIViewportUniforms) == 64);

/** @brief 每绘制命令 push constant: 32 字节。 */
struct UiPushConstants
{
    std::array<float, 4> Params{};   // x = 圆角半径 px, y = 采样纹理 0/1, z = AA 宽度 px
    std::array<float, 4> Rect{};     // (minX, minY, maxX, maxY) 逻辑像素矩形
};
static_assert(sizeof(UiPushConstants) == 32);

} // namespace pictor::mirfak::ui
