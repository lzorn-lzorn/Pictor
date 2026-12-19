#pragma once
// ============================================================================
// SceneShaderLayout.hpp — scene_unlit 着色器的 C++/HLSL 布局契约
// ============================================================================
//
// 与 shaders/hlsl/scene_unlit.*.hlsl 一一对应; 任何改动必须同步两侧。
// 矩阵约定: C++ 侧存储列主序(第 i 列的 4 个分量连续), 与 HLSL float4x4 一致。

#include <infra/math/Matrix.hpp>

#include <array>
#include <cstdint>

namespace pictor::mirfak::render {

/** @brief 帧级 UBO(set0/binding0): 128 字节。 */
struct SceneFrameUniforms
{
    std::array<float, 16> ViewProj{};     // 列主序
    std::array<float, 4>  CameraPos{};
    std::array<float, 4>  LightDir{};     // 指向光(已归一)
    std::array<float, 4>  LightColor{};   // rgb = 线性色, w = 强度
    std::array<float, 4>  Ambient{};
};
static_assert(sizeof(SceneFrameUniforms) == 128);

/** @brief 每对象 push constant: 80 字节。 */
struct SceneObjectPush
{
    std::array<float, 16> Model{};        // 列主序
    std::array<float, 4>  BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(SceneObjectPush) == 80);

/** @brief 行主序 Mat4f → 列主序 16 分量存储。 */
inline void storeMat4ColumnMajor(infra::Mat4f const& M, std::array<float, 16>& Out) noexcept
{
    for (int Col = 0; Col < 4; ++Col) {
        for (int Row = 0; Row < 4; ++Row) {
            Out[Col * 4 + Row] = M[Row][Col];
        }
    }
}

} // namespace pictor::mirfak::render
