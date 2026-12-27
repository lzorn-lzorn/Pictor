#pragma once
// ============================================================================
// SkeletonData.hpp — 骨架中间表示(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   骨骼层级的最小中间表示: 名称、父索引、绑定姿态(BonePose)。是角色聚合
//   资产(CharacterAsset)与蒙皮网格(JOINTS_0)共同引用的"骨骼字典"。
//
// [坐标与约定]
//   * 右手系、米制(随 glTF 源语义); 本模块不做单位换算;
//   * 层级: Parents[i] = 第 i 根骨骼的父骨骼索引; -1 = 根(每骨架至少一个根);
//   * BonePose 为局部 TRS: 平移(Tx,Ty,Tz)、单位四元数旋转(Qx,Qy,Qz,Qw)、
//     缩放(Sx,Sy,Sz); 缺省 = 单位姿态;
//   * 一致性: BoneNames / Parents / BindPoses 三者长度必须相等(serialize
//     与 deserialize 均校验, 不一致显式拒绝)。
//
// [二进制格式(SerdeBinaryEngine 后端, 小端)]
//   顶层 SerdeObject(带 schema 版本):
//     "version" : uint (1)
//     "name"    : string
//     "bones"   : string 数组
//     "parents" : SerdeBinary(int32 数组块)
//     "bindPoses": SerdeBinary(BonePose POD 数组块, 每元素 40B)
//   反序列化全量界内校验(数量一致/块大小整除/父索引合法), 任意输入不崩溃。

#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace infra::skeleton {

/**
 * @brief 骨骼局部绑定姿态(TRS)。POD, 40 字节; 缺省为单位姿态。
 * @note 旋转为归一化四元数(x, y, z, w); 序列化不重算单位化。
 */
struct BonePose {
    float Tx{0.0f}, Ty{0.0f}, Tz{0.0f};   // 平移
    float Qx{0.0f}, Qy{0.0f}, Qz{0.0f}, Qw{1.0f};   // 旋转(单位四元数)
    float Sx{1.0f}, Sy{1.0f}, Sz{1.0f};  // 缩放

    [[nodiscard]] bool operator==(BonePose const&) const = default;
};

/**
 * @brief 骨架数据: 骨骼名 / 父索引 / 绑定姿态(长度必须一致)。
 */
struct PICTOR_CORE_API SkeletonData {
    std::string Name;                          // 骨架名(可为空)
    std::vector<std::string> BoneNames;        // 骨骼名(允许重复, 检索取首个)
    std::vector<int32_t> Parents;              // 父索引; -1 = 根
    std::vector<BonePose> BindPoses;           // 局部绑定姿态

    /** @brief 结构一致性: 三个数组等长且父索引引用合法(-1 或 [0, N))。 */
    [[nodiscard]] bool isValid() const noexcept;

    /** @brief 按名查找骨骼(线性, O(n); 区分大小写)。 */
    [[nodiscard]] std::optional<uint32_t>
    findBone(std::string_view BoneName) const noexcept;

    /** @brief 序列化为二进制(见头注释格式); 失败返回诊断。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制反序列化(全量校验); 失败返回诊断。 */
    [[nodiscard]] static std::expected<SkeletonData, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

} // namespace infra::skeleton
