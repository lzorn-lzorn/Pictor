// ============================================================================
// CookedMeshData.hpp — 网格烹饪中间表示(焊接/法线/切线/LOD/凸包)
// ============================================================================
//
// [定位]
//   网格烹饪管线的输入/输出结构: 在通用 MeshData(位置+法线+UV)基础上增加
//   切线, 是 cookmesh 各算法的共同载体。值语义, 序列化为纯函数。
//
// [二进制封装(经二进制 ADT)]
//   object { vertices: binary(N × 44B, 11×f32 小端: Position.xyz, Normal.xyz,
//            Tangent.xyz, U, V), indices: binary(M × 4B, u32 小端) }
//   硬上限: 顶点 ≤ 16M, 索引 ≤ 64M; 反序列化拒绝截断/越界/非有限值。

#pragma once
#include <infra/asset/mesh/MeshData.hpp>
#include <infra/common/Export.hpp>
#include <infra/math/Geometry.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::cookmesh {

/** @brief 烹饪顶点: 位置 + 法线 + 切线 + UV0(POD, 44 字节)。 */
struct PICTOR_CORE_API CookedVertex {
    float PositionX{0}, PositionY{0}, PositionZ{0};
    float NormalX{0}, NormalY{0}, NormalZ{0};
    float TangentX{0}, TangentY{0}, TangentZ{0};
    float U{0}, V{0};
};

/** @brief 烹饪网格: 顶点/索引(索引为三角形列表, 3 的倍数)。 */
struct PICTOR_CORE_API CookedMeshData {
    std::vector<CookedVertex> Vertices;
    std::vector<uint32_t> Indices;

    /** @brief 重算包围盒(空网格得零盒)。 */
    [[nodiscard]] infra::AABB computeBounds() const noexcept;

    /** @brief 从通用网格中间表示转换(切线置零)。 */
    [[nodiscard]] static CookedMeshData fromMeshData(infra::asset::MeshData const& Mesh);

    /** @brief 转回通用网格中间表示(切线丢弃, 重算包围盒)。 */
    [[nodiscard]] infra::asset::MeshData toMeshData() const;

    /** @brief 序列化为二进制 ADT 对象(确定性: 固定布局, 无时间戳)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制 ADT 反序列化(全量界内校验)。 */
    [[nodiscard]] static std::expected<CookedMeshData, std::string>
    deserialize(std::span<std::byte const> Bytes) noexcept;
};

} // namespace infra::cookmesh
