// ============================================================================
// ImageCook.hpp — RGBA8 CPU 图像处理(尺寸规范化 / mip 链 / 颜色空间转换)
// ============================================================================
//
// [定位]
//   纹理烹饪的像素级基础运算。全部为纯确定性函数: 相同输入恒产出相同
//   输出, 无静态可变状态, 无时间戳, 任意线程可并发调用。像素格式固定为
//   RGBA8(非预乘), Pixels 长度恒为 Width * Height * 4。
//
// [职责边界] 只做 CPU 像素运算, 不做 GPU 上传(由渲染端负责)。

#pragma once
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::cooktexture {

/** @brief RGBA8 CPU 图像缓冲(Pixels 长度恒为 Width * Height * 4)。 */
struct PICTOR_CORE_API ImageBuffer {
    uint32_t Width{0};
    uint32_t Height{0};
    std::vector<uint8_t> Pixels;
};

/** @brief 尺寸规范化策略(POT = 2 的幂)。 */
enum class ESizePolicy : uint8_t {
    Keep,        ///< 保持原尺寸
    FloorPow2,   ///< 取不超过各边的最大 2 的幂, 再双线性缩放
    NearestPow2, ///< 取最接近各边的 2 的幂(距离相等取上界), 再双线性缩放
};

/**
 * @brief 双线性缩放(RGBA 各通道独立; 边缘钳制采样)。
 * @param Image 源图像; 尺寸与像素不匹配时返回空图像
 * @param NewW 目标宽度; 0 视为空
 * @param NewH 目标高度; 0 视为空
 * @return 目标尺寸图像; 无效输入返回 {0, 0, {}}
 */
[[nodiscard]] PICTOR_CORE_API ImageBuffer resizeBilinear(
    ImageBuffer const& Image, uint32_t NewW, uint32_t NewH);

/**
 * @brief 生成 mip 链: 第 0 层为源图像, 每层为上一层尺寸减半(min 1x1)的
 *        2x2 盒式平均(奇数边钳制采样, 和 +2 再除 4 的四舍五入)。
 * @param Image 源图像; 无效输入返回空链
 * @param LevelCount 0 = 生成到 1x1 的全部层级(1x1 不重复); 否则固定层数,
 *        超出自然链长后重复 1x1
 * @return 层级数组, 首元素即输入
 */
[[nodiscard]] PICTOR_CORE_API std::vector<ImageBuffer> computeMipChain(
    ImageBuffer const& Image, uint32_t LevelCount);

/**
 * @brief sRGB → 线性空间(仅 RGB, alpha 原样; 静态 256 项 uint8→float LUT)。
 * @param Image 源图像; 无效输入返回空图像
 */
[[nodiscard]] PICTOR_CORE_API ImageBuffer doConvertSrgbToLinear(ImageBuffer const& Image);

/**
 * @brief 线性空间 → sRGB(仅 RGB, alpha 原样; 输入钳制到 [0,1], 输出四舍五入)。
 * @param Image 源图像; 无效输入返回空图像
 */
[[nodiscard]] PICTOR_CORE_API ImageBuffer doConvertLinearToSrgb(ImageBuffer const& Image);

/**
 * @brief 线性空间 mip 链: 每层先把上一层转线性 → 盒式平均 → 转回 sRGB,
 *        避免在 sRGB 空间直接平均造成的偏暗。第 0 层为输入(sRGB)原样。
 * @param Image 源图像; 无效输入返回空链
 * @param LevelCount 语义同 computeMipChain
 */
[[nodiscard]] PICTOR_CORE_API std::vector<ImageBuffer> computeMipChainSrgb(
    ImageBuffer const& Image, uint32_t LevelCount);

/**
 * @brief 按策略规范化尺寸。
 * @param Image 源图像; 无效输入返回空图像
 * @param Policy Keep 返回拷贝; FloorPow2/NearestPow2 先计算目标 POT 再
 *        双线性缩放(已是 POT 时数值不变)
 */
[[nodiscard]] PICTOR_CORE_API ImageBuffer normalizeSize(
    ImageBuffer const& Image, ESizePolicy Policy);

/**
 * @brief 序列化为二进制 ADT 对象 { w: uint, h: uint, pixels: binary }。
 * @param Image 尺寸与像素不匹配时返回错误
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
serializeImage(ImageBuffer const& Image);

/**
 * @brief 从二进制 ADT 反序列化(全量界内校验: 字段类型/缺失/尺寸上限/
 *        像素长度精确匹配)。
 * @param Bytes 序列化字节
 */
[[nodiscard]] PICTOR_CORE_API std::expected<ImageBuffer, std::string>
deserializeImage(std::span<std::byte const> Bytes);

} // namespace infra::cooktexture
