#pragma once
// ============================================================================
// AnimationTools.hpp — 动画处理工具(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   剪辑级的纯函数工具集(全部无静态状态、可重入、确定性):
//     * doRetarget       — 按骨骼映射表重映射通道(未映射通道丢弃);
//     * extractRootMotion — 摘除根骨骼平移通道 → 位移轨(动作胶囊/根运动);
//     * quantizeClip / dequantizeClip — 半精度曲线压缩(无损往返 + 保真
//       有损压缩); 四元数按"最小三分量 + 丢弃分量索引 + 符号位"编码;
//     * reduceKeys       — Ramer-Douglas-Peucker 关键帧消减(位置/缩放按
//       3D 点距, 旋转按 4D 点距; 保留端点, 结果确定)。

#include <infra/asset/skeleton/AnimationClipData.hpp>
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace infra::skeleton {

/**
 * @brief 重定向配置: 源骨骼 → 目标骨骼的映射表(源/目标为骨骼索引)。
 * @note 多个条目同源时取首个匹配(确定性)。
 */
struct RetargetProfile {
    std::string Name;
    std::vector<std::pair<uint32_t, uint32_t>> BoneMap;   // (源, 目标)
};

/**
 * @brief 按配置重定向剪辑: 通道 BoneIndex 按映射重写, 未映射通道丢弃。
 * @param Clip    源剪辑(不修改)
 * @param Profile 骨骼映射表
 * @return 重定向后的剪辑(名称/时长/事件保留)
 */
[[nodiscard]] PICTOR_CORE_API AnimationClipData
doRetarget(AnimationClipData const& Clip, RetargetProfile const& Profile);

/**
 * @brief 根运动位移轨(平移关键帧 + 旋转关键帧)。
 */
struct MotionTrack {
    std::vector<Keyframe3> PositionKeys;
    std::vector<Keyframe4> RotationKeys;

    [[nodiscard]] bool operator==(MotionTrack const&) const = default;
};

/**
 * @brief 摘除根骨骼平移通道: 剪辑中该通道的平移关键帧移入位移轨。
 * @param Clip          源剪辑(不修改)
 * @param RootBoneIndex 根骨骼索引
 * @return (清理后的剪辑, 位移轨); 无该骨骼的通道时返回错误
 * @note v1 仅摘除平移; 根骨骼旋转/缩放保留在剪辑内(位移轨为后续版本
 *       预留旋转位)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::pair<AnimationClipData, MotionTrack>, std::string>
extractRootMotion(AnimationClipData const& Clip, uint32_t RootBoneIndex);

/** @brief 半精度关键帧: 时间(float) + 三分量(half)。POD。 */
struct QuantizedKey3 {
    float Time{0.0f};
    uint16_t X{0}, Y{0}, Z{0};

    [[nodiscard]] bool operator==(QuantizedKey3 const&) const = default;
};

/**
 * @brief 半精度四元关键帧: 时间 + 最小三分量(half) + 丢弃分量索引 + 符号。
 * @note Dropped ∈ [0,4) 为被丢弃的模长最大分量; 反量化时该分量 =
 *       ±sqrt(1 - a² - b² - c²)(Sign = 1 取负)。POD。
 */
struct QuantizedKey4 {
    float Time{0.0f};
    uint16_t A{0}, B{0}, C{0};
    uint8_t Dropped{3};
    uint8_t Sign{0};

    [[nodiscard]] bool operator==(QuantizedKey4 const&) const = default;
};

/** @brief 半精度动画通道。 */
struct QuantizedChannel {
    uint32_t BoneIndex{0};
    std::vector<QuantizedKey3> PositionKeys;
    std::vector<QuantizedKey4> RotationKeys;
    std::vector<QuantizedKey3> ScaleKeys;

    [[nodiscard]] bool operator==(QuantizedChannel const&) const = default;
};

/**
 * @brief 半精度量化剪辑(压缩中间表示; 时间仍为 float)。
 */
struct PICTOR_CORE_API QuantizedClip {
    std::string Name;
    float Duration{0.0f};
    std::vector<QuantizedChannel> Channels;
    std::vector<EventKey> Events;

    /** @brief 序列化为二进制; 失败返回诊断。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制反序列化(全量校验); 失败返回诊断。 */
    [[nodiscard]] static std::expected<QuantizedClip, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

/**
 * @brief float32 → float16(IEEE 754 half; 就近舍入, 溢出到 ±inf)。
 */
[[nodiscard]] PICTOR_CORE_API uint16_t floatToHalf(float Value) noexcept;

/**
 * @brief float16 → float32(IEEE 754 half; 次正规数规范化)。
 */
[[nodiscard]] PICTOR_CORE_API float halfToFloat(uint16_t Half) noexcept;

/**
 * @brief 剪辑 → 半精度量化剪辑(时间保持 float32)。
 */
[[nodiscard]] PICTOR_CORE_API QuantizedClip quantizeClip(AnimationClipData const& Clip);

/**
 * @brief 半精度量化剪辑 → 剪辑(四元数重建后防御性归一化)。
 */
[[nodiscard]] PICTOR_CORE_API AnimationClipData dequantizeClip(QuantizedClip const& Clip);

/**
 * @brief Ramer-Douglas-Peucker 关键帧消减(每通道独立, 保留端点)。
 * @param Clip              源剪辑(不修改)
 * @param PositionTolerance 位置/缩放通道的 3D 点距阈值(仅分量, 不含时间)
 * @param RotationTolerance 旋转通道的 4D 点距阈值
 * @return 消减后的剪辑(名称/时长/事件保留)
 * @note 容差 < 0 视为不消减; 结果确定(迭代栈实现, 无递归深度问题)。
 */
[[nodiscard]] PICTOR_CORE_API AnimationClipData
reduceKeys(AnimationClipData const& Clip, float PositionTolerance, float RotationTolerance);

} // namespace infra::skeleton
