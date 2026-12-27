#pragma once
// ============================================================================
// AnimationClipData.hpp — 动画剪辑中间表示(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   骨骼动画剪辑: 每根骨骼一条 BoneChannel(位置/旋转/缩放三组关键帧),
//   加一组命名事件(EventKey)。采样约定:
//     * 关键帧按 Time 升序(序列化不排序, 由翻译器/工具保证; 采样按有序假定);
//     * 区间外钳制到端点; 区间内位置/缩放线性插值(lerp), 旋转球面线性
//       插值(nlerp, 结果归一化);
//     * 旋转四元数为 (x, y, z, w)。
//
// [二进制格式(SerdeBinaryEngine 后端, 小端)]
//   顶层 SerdeObject(带 schema 版本):
//     "version"  : uint (1)
//     "name"     : string
//     "duration" : double
//     "channels" : array of object:
//         "boneIndex"    : uint
//         "positionKeys" : SerdeBinary(Keyframe3 POD 数组块)
//         "rotationKeys" : SerdeBinary(Keyframe4 POD 数组块)
//         "scaleKeys"    : SerdeBinary(Keyframe3 POD 数组块)
//     "events"   : array of object: "time" double + "name" string
//   反序列化全量界内校验(块大小整除/时间有限), 任意输入不崩溃。

#include <infra/common/Export.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::skeleton {

/** @brief 三元关键帧(位置/缩放): 时间 + 分量。POD, 16 字节。 */
struct Keyframe3 {
    float Time{0.0f};
    float X{0.0f}, Y{0.0f}, Z{0.0f};

    [[nodiscard]] bool operator==(Keyframe3 const&) const = default;
};

/** @brief 四元关键帧(旋转): 时间 + (x, y, z, w)。POD, 20 字节。 */
struct Keyframe4 {
    float Time{0.0f};
    float X{0.0f}, Y{0.0f}, Z{0.0f}, W{0.0f};

    [[nodiscard]] bool operator==(Keyframe4 const&) const = default;
};

/**
 * @brief 单骨骼动画通道: 位置/旋转/缩放关键帧(任一组可为空)。
 */
struct BoneChannel {
    uint32_t BoneIndex{0};             // 引用 SkeletonData 骨骼索引
    std::vector<Keyframe3> PositionKeys;
    std::vector<Keyframe4> RotationKeys;
    std::vector<Keyframe3> ScaleKeys;

    [[nodiscard]] bool operator==(BoneChannel const&) const = default;
};

/** @brief 命名动画事件(时间点 + 名称)。 */
struct EventKey {
    float Time{0.0f};
    std::string Name;

    [[nodiscard]] bool operator==(EventKey const&) const = default;
};

/**
 * @brief 动画剪辑: 通道集 + 事件轨; Duration = 全通道最大关键帧时间。
 */
struct PICTOR_CORE_API AnimationClipData {
    std::string Name;
    float Duration{0.0f};
    std::vector<BoneChannel> Channels;
    std::vector<EventKey> Events;

    /** @brief 序列化为二进制(见头注释格式); 失败返回诊断。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制反序列化(全量校验); 失败返回诊断。 */
    [[nodiscard]] static std::expected<AnimationClipData, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

/**
 * @brief 采样骨骼位置(线性插值; 无通道/无关键帧返回零向量)。
 * @param Clip      剪辑(关键帧按时间升序)
 * @param BoneIndex 骨骼索引
 * @param Time      采样时间(秒; 区间外钳制到端点)
 * @return (x, y, z)
 */
[[nodiscard]] PICTOR_CORE_API std::array<float, 3>
samplePosition(AnimationClipData const& Clip, uint32_t BoneIndex, float Time) noexcept;

/**
 * @brief 采样骨骼旋转(nlerp, 结果归一化; 无通道/无关键帧返回单位四元数)。
 * @param Clip      剪辑(关键帧按时间升序)
 * @param BoneIndex 骨骼索引
 * @param Time      采样时间(秒; 区间外钳制到端点)
 * @return (x, y, z, w), 模长 1
 */
[[nodiscard]] PICTOR_CORE_API std::array<float, 4>
sampleRotation(AnimationClipData const& Clip, uint32_t BoneIndex, float Time) noexcept;

} // namespace infra::skeleton
