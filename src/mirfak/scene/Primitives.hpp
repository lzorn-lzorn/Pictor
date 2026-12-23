#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// Primitives.hpp — 基础几何体生成
// ============================================================================
//
// 顶点布局 v2: VertexP3N3C4UV2(位置 + 法线 + 颜色 + UV, 48B), 与 scene_unlit/
// scene_pbr 着色器一致(UV 供材质贴图/法线贴图采样; 调试线 UV 恒 0)。
// 所有图元为右手系、外表面正向(CCW 正面, 与 RHI 默认 FrontFace 一致)。

#include <infra/math/Geometry.hpp>

#include <cstdint>
#include <vector>

namespace pictor::mirfak::scene {

struct VertexPositionNormalColor
{
    float PositionX{0}, PositionY{0}, PositionZ{0};
    float NormalX{0}, NormalY{0}, NormalZ{0};
    float R{1}, G{1}, B{1}, A{1};
    float U{0}, V{0};   // v2: 材质贴图 UV(调试线/无 UV 资产恒 0)
};

static_assert(sizeof(VertexPositionNormalColor) == 48, "顶点布局 P3N3C4UV2 = 48B");

struct PrimitiveMesh
{
    std::vector<VertexPositionNormalColor> Vertices;
    std::vector<uint32_t> Indices;
    infra::AABB Bounds{};

    void computeBounds() noexcept;
};

/** @brief 立方体(半边长 HalfExtent)。 */
[[nodiscard]] PICTOR_CORE_API PrimitiveMesh makeCube(float HalfExtent = 0.5f);

/** @brief UV 球(经线 Sectors × 纬线 Rings)。 */
[[nodiscard]] PrimitiveMesh makeUVSphere(uint32_t Sectors = 24, uint32_t Rings = 16, float Radius = 0.5f);

/** @brief 二十面体细分球(细分次数 Subdivisions)。 */
[[nodiscard]] PICTOR_CORE_API PrimitiveMesh makeIcosphere(uint32_t Subdivisions = 2, float Radius = 0.5f);

/** @brief XZ 平面(半边长 HalfExtent, 法线 +Y, 顶点色全白)。 */
[[nodiscard]] PICTOR_CORE_API PrimitiveMesh makePlane(float HalfExtent = 10.0f);

} // namespace pictor::mirfak::scene
