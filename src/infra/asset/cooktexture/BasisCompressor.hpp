#pragma once
// ============================================================================
// BasisCompressor.hpp — GPU 压缩步骤: RGBA8 → ETC1S/UASTC 超压缩 KTX2
// ============================================================================
//
// [定位]
//   纹理烹饪管线中"GPU 压缩"一步: 把 CPU 侧 RGBA8 图像编码为带 basis
//   超压缩的单 mip KTX2 容器, 运行时直接上传/转码。编码经 libktx 的
//   basisu 编码器(PRIVATE 依赖; KTX 构建已开启 KTX_FEATURE_BASISU_ENCODE)。
//
// [职责边界]
//   只做 RGBA8 → KTX2 编码, 不做解码/转码(infra::texture 负责)与 GPU 上传
//   (渲染端负责)。纯确定性函数: 相同输入+选项恒产出相同字节(单线程、
//   RDO 关闭), 任意线程可并发调用。
//
// [尺寸契约]
//   * UASTC: 任意 ≥1 尺寸可用(basisu 内部对非 4 倍数边做边界复制补齐,
//     解码时按原始尺寸裁回, 1x1 亦可)。
//   * ETC1S: 要求宽高均为 4 的倍数, 否则返回错误(明确拒绝, 不隐式填充;
//     填充策略属于上层管线决策)。
//
// [质量契约]
//   BasisEncodeOptions::Quality 为统一"质量/耗时"旋钮, 语义随模式:
//   * ETC1S: 直接作为 basisu qualityLevel(有效 [1,255], 缺省 128);
//   * UASTC: 打包级别 [0,4] = FASTEST..VERYSLOW; 缺省 128 映射为
//     DEFAULT(2), 其余 >4 的值钳制为 4(VERYSLOW)。
//
// [sRGB 契约]
//   Options.Srgb=true 时以 VK_FORMAT_R8G8B8A8_SRGB 创建纹理: KTX2 DFD 的
//   传输函数记为 sRGB, libktx 据此开启编码器 sRGB 选项(set_srgb_options)。
//   像素值本身不做空间转换(按原值编码)。

#include <infra/asset/cooktexture/ImageCook.hpp>
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace infra::cooktexture {

/** @brief basis 超压缩模式。 */
enum class EBasisMode : uint8_t {
    Etc1s, ///< ETC1S + BasisLZ(尺寸须为 4 的倍数)
    Uastc, ///< UASTC LDR 4x4(任意 ≥1 尺寸)
};

/** @brief 模式诊断文本。 */
[[nodiscard]] constexpr std::string_view basisModeName(EBasisMode Mode) noexcept
{
    using namespace std::string_view_literals;
    switch (Mode) {
    case EBasisMode::Etc1s: return "etc1s"sv;
    case EBasisMode::Uastc: return "uastc"sv;
    default:                return "unknown"sv;
    }
}

/**
 * @brief 编码选项。
 * @note Quality 语义: ETC1S=[1,255] qualityLevel; UASTC=[0,4] 打包级别
 *       (0=FASTEST … 4=VERYSLOW), 缺省 128 映射为 DEFAULT(2), 其余 >4
 *       钳制为 4; 详见头文件 [质量契约] 一节。
 */
struct PICTOR_CORE_API BasisEncodeOptions {
    EBasisMode Mode{EBasisMode::Uastc}; ///< 超压缩模式
    uint32_t Quality{128};              ///< 质量/耗时(模式语义见上)
    bool Srgb{false};                   ///< 源像素是否 sRGB 编码(写入 DFD 传输函数)
};

/**
 * @brief RGBA8 图像 → 单 mip 的 basis 超压缩 KTX2 字节。
 * @param Image 源图像; 尺寸与像素长度不匹配、宽或高为 0 时返回错误
 * @param Options 编码选项(见 BasisEncodeOptions 与头文件契约)
 * @return KTX2 字节; 失败返回 "basis: ..." 诊断
 * @note 确定性: 相同输入+选项恒产出相同字节; ETC1S 要求宽高均为 4 的
 *       倍数, 否则返回错误(UASTC 无此限制)。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
encodeBasis(ImageBuffer const& Image, BasisEncodeOptions const& Options);

} // namespace infra::cooktexture
