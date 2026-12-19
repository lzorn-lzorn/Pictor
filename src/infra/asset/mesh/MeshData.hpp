#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// MeshData.hpp — 格式无关的 CPU 网格中间表示(infra/asset 模块)
// ============================================================================
//
// [定位]
//   全引擎通用的 CPU 网格结构: 翻译器(OBJ/glTF/FBX…)把源格式翻译成它,
//   构建层把它编码进 Asset 负载, 消费方(渲染/物理/序列化)经 codec 解出。
//   放置于 infra::asset 而非渲染模块, 因为它跨模块通用(提升为通用模块)。
//
// [二进制封装(PMS1, 小端; 与 Asset 的 PAS1 同风格)]
//   +0  u32 Magic        'PMS1' = 0x31534D50
//   +4  u16 Version      当前 1
//   +6  u16 Flags        保留(必须为 0, 未识别位显式拒绝)
//   +8  u32 VertexCount
//   +12 u32 IndexCount
//   +16 12×f32 Bounds    (Min.xyz, Max.xyz)
//   +64 顶点区: VertexCount × 32B (8×f32: Position.xyz, Normal.xyz, U, V)
//   其后索引区: IndexCount × 4B (u32 LE)
//   硬上限(反恶意输入): 顶点 ≤ 16M, 索引 ≤ 64M, 总长必须精确匹配。
//
// [线程契约] 值语义; serialize/deserialize 为纯函数, 任意线程可调用。

#include <infra/math/Geometry.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::asset {

/** @brief 网格顶点: 位置 + 法线 + UV0(布局固定, 与渲染模块顶点布局互相映射)。 */
struct MeshVertex {
    float PositionX{0}, PositionY{0}, PositionZ{0};
    float NormalX{0}, NormalY{0}, NormalZ{0};
    float U{0}, V{0};
};

/** @brief CPU 网格: 顶点/索引 + AABB(索引为三角形列表, 3 的倍数)。 */
struct PICTOR_CORE_API MeshData {
    std::vector<MeshVertex> Vertices;
    std::vector<uint32_t> Indices;
    infra::AABB Bounds{};

    /** @brief 重算包围盒(空网格得零盒)。 */
    void computeBounds() noexcept;

    /** @brief 序列化为 PMS1 二进制(确定性: 固定布局, 无时间戳)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从 PMS1 二进制反序列化(全量界内校验; 拒绝截断/越界/未知位)。 */
    [[nodiscard]] static std::expected<MeshData, std::string>
    deserialize(std::span<std::byte const> Bytes) noexcept;
};

} // namespace infra::asset
