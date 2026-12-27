#pragma once
// ============================================================================
// SkinnedMeshData.hpp — 蒙皮网格中间表示(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   带蒙皮属性(骨骼索引 + 骨骼权重)的 CPU 网格中间表示, 供角色聚合资产
//   (CharacterAsset)承载。布局为 GPU 友好的紧凑数组:
//
//   Positions   : x,y,z 每顶点 3 float(顶点数 = size/3)
//   Normals     : x,y,z 每顶点 3 float(与位置等长)
//   Uvs         : u,v   每顶点 2 float(与位置等长)
//   Indices     : 三角形索引(通常为 3 的倍数; 本模块不强制)
//   BoneIndices : 每顶点 1 个 uint32, 4 个 uint8 关节索引按低字节起打包
//   BoneWeights : 每顶点 4 float(可未归一; 消费方自行归一)
//
//   一致性: Positions/Normals/Uvs/BoneIndices/BoneWeights 的行数(顶点数)
//   必须一致; 每顶点固定 4 组骨骼影响(不足补 0)。
//
// [二进制格式(SerdeBinaryEngine 后端, 小端)]
//   顶层 SerdeObject(带 schema 版本):
//     "version"    : uint (1)
//     "positions"  : SerdeBinary(float 数组块)
//     "normals"    : SerdeBinary
//     "uvs"        : SerdeBinary
//     "indices"    : SerdeBinary(uint32 数组块)
//     "boneIndices": SerdeBinary(uint32 数组块, 4x u8 打包)
//     "boneWeights": SerdeBinary(float 数组块)
//   反序列化全量界内校验(顶点行数一致/块大小合法), 任意输入不崩溃。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::skeleton {

/**
 * @brief 蒙皮网格: 位置/法线/UV/索引/骨骼索引(4x u8 打包)/骨骼权重。
 */
struct PICTOR_CORE_API SkinnedMeshData {
    std::vector<float> Positions;      // x,y,z 每顶点
    std::vector<float> Normals;        // x,y,z 每顶点
    std::vector<float> Uvs;            // u,v 每顶点
    std::vector<uint32_t> Indices;     // 三角形索引
    std::vector<uint32_t> BoneIndices; // 每顶点 4x u8 关节索引(低字节 = 影响 0)
    std::vector<float> BoneWeights;    // 每顶点 4 float

    /** @brief 顶点数 = Positions.size() / 3。 */
    [[nodiscard]] size_t vertexCount() const noexcept { return Positions.size() / 3; }

    /** @brief 结构一致性: 各顶点属性行数一致, 索引不超过顶点数。 */
    [[nodiscard]] bool isValid() const noexcept;

    /** @brief 序列化为二进制(见头注释格式); 失败返回诊断。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制反序列化(全量校验); 失败返回诊断。 */
    [[nodiscard]] static std::expected<SkinnedMeshData, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

} // namespace infra::skeleton
