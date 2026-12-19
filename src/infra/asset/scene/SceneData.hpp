#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// SceneData.hpp — 格式无关的 CPU 场景中间表示(infra/asset 模块)
// ============================================================================
//
// [定位]
//   全引擎通用的"静态场景"CPU 结构: 命名对象 + TRS 变换 + 网格。OBJ 多对象
//   (o/g) 翻译为它; glTF/FBX/USD 的场景图翻译为它(嵌套层级在翻译层摊平,
//   摊平策略属管线步骤)。放置于 infra::asset 与 MeshData 同理(通用模块)。
//
// [二进制封装(PSC1, 小端; 嵌套 PMS1 网格块)]
//   +0  u32 Magic        'PSC1' = 0x31435350
//   +4  u16 Version      当前 1
//   +6  u16 Flags        保留(必须为 0)
//   +8  u32 ObjectCount
//   +12 u32 NameLen      场景名 UTF-8 字节数
//   +16 NameBytes        场景名
//   其后每个对象:
//     u16 ObjectNameLen + 名称字节
//     10×f32 Transform(Position.xyz, Quaternion.xyzw, Scale.xyz)
//     u64 MeshBytes + PMS1 网格块(见 MeshData.hpp)
//   硬上限: 对象数 ≤ 65536, 对象名 ≤ 4095 字节, 总长精确匹配。

#include <infra/asset/mesh/MeshData.hpp>
#include <infra/math/Transform.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::asset {

/** @brief 场景对象: 名称 + 局部到世界变换 + 网格。 */
struct SceneObject {
    std::string Name;
    infra::Transform LocalToWorld;
    MeshData Mesh;
};

/** @brief 静态场景: 命名对象集合(扁平; 层级摊平在翻译层完成)。 */
struct PICTOR_CORE_API SceneData {
    std::string Name;
    std::vector<SceneObject> Objects;

    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;
    [[nodiscard]] static std::expected<SceneData, std::string>
    deserialize(std::span<std::byte const> Bytes) noexcept;
};

} // namespace infra::asset
