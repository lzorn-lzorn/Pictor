#pragma once
// ============================================================================
// Primitives.hpp — 基础几何体生成
// ============================================================================
//
// 顶点布局 v1: VertexP3N3C4(位置 + 法线 + 颜色), 与 scene_unlit 着色器一致。
// 所有图元为右手系、外表面正向(CCW 正面, 与 RHI 默认 FrontFace 一致)。

#include <infra/math/Geometry.hpp>

#include <cstdint>
#include <vector>

namespace pictor::mirfak::scene {

struct VertexP3N3C4
{
    float PX, PY, PZ;
    float NX, NY, NZ;
    float R, G, B, A;
};

struct PrimitiveMesh
{
    std::vector<VertexP3N3C4> Vertices;
    std::vector<uint32_t> Indices;
    infra::AABB Bounds{};

    void computeBounds() noexcept;
};

/** @brief 立方体(半边长 HalfExtent)。 */
[[nodiscard]] PrimitiveMesh makeCube(float HalfExtent = 0.5f);

/** @brief UV 球(经线 Sectors × 纬线 Rings)。 */
[[nodiscard]] PrimitiveMesh makeUVSphere(uint32_t Sectors = 24, uint32_t Rings = 16, float Radius = 0.5f);

/** @brief 二十面体细分球(细分次数 Subdivisions)。 */
[[nodiscard]] PrimitiveMesh makeIcosphere(uint32_t Subdivisions = 2, float Radius = 0.5f);

/** @brief XZ 平面(半边长 HalfExtent, 法线 +Y, 顶点色全白)。 */
[[nodiscard]] PrimitiveMesh makePlane(float HalfExtent = 10.0f);

} // namespace pictor::mirfak::scene
