#pragma once
// ============================================================================
// AssetBinding.hpp — infra::image 与 infra::asset 的显式集成点(infra/image)
// ============================================================================
//
// [解耦方向]
//   infra::asset 不依赖 infra::image; 本文件把图像能力以"显式注册"注入
//   资产系统:
//     ImageAssetCodec      Image/Texture → ImageFile(RGBA8, 复用 stb 解码)
//     ImageSourceTranslator 图像源文件 → 结构校验 + 像素限额 → Asset(Image)
//   引擎引导或测试自行调用 registerAssetIntegration —— 不依赖静态初始化
//   顺序(与 AssetCodecRegistry 的"注册须先于解码"契约一致)。
//
// [v1 边界]
//   Texture 与 Image 同解码(RGBA8); mip 生成/块压缩(ASTC/BC7)是后续管线
//   步骤。DDS/KTX2/ASTC 容器翻译器不在本文件(需 KTX-Software 等, 后续)。

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/translators/ITranslator.hpp>

namespace infra::image {

/** @brief 图像/纹理资产类别常量(类别→含义的映射归本模块所有)。 */
inline constexpr infra::asset::EAssetType ImageAssetType{infra::asset::EAssetType::Image};
inline constexpr infra::asset::EAssetType TextureAssetType{infra::asset::EAssetType::Texture};

/**
 * @brief 显式注册图像资产集成(codec + 源翻译器)。
 * @note 重复调用幂等(codec 注册表拒绝同类别二次注册; 翻译器注册表按 id 去重)。
 */
PICTOR_CORE_API void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::image
