#pragma once
// ============================================================================
// AssetBinding.hpp — infra::texture 与 infra::asset 的显式集成点(infra/asset/texture)
// ============================================================================
//
// [解耦方向]
//   infra::asset 不依赖任何纹理解码知识; 本文件把纹理资产的全部能力以
//   "显式注册"注入资产系统(类别常量归本模块所有, 引擎/测试引导时调用):
//     Texture            源图(PNG/JPEG/WebP…) → ImageFile(RGBA8, stb 解码)
//     TextureContainer   KTX1/KTX2/DDS 容器 → ContainerTexture(校验/元数据)
//   引擎引导或测试自行调用 registerAssetIntegration —— 不依赖静态初始化
//   顺序(与 AssetCodecRegistry 的"注册须先于解码"契约一致)。
//
// [导入模式] 由 ImportSettings::TextureMode 决定(仅容器翻译器):
//   PassThrough(缺省)  — 负载 = 原始容器字节(结构校验后透传);
//   TranscodeRgba8      — KTX2 basis 超压缩 → 非超压缩 RGBA8 KTX2 重写;
//                         KTX1/DDS/块压缩非 basis 数据 → Unsupported。
//
// [v1 边界]
//   UI 精灵与 PBR 贴图共用 Texture 类别, 策略差异(mip 生成/块压缩/颜色空间)
//   由导入设置与管线预设承载, 不另设类别。

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/translators/ITranslator.hpp>

namespace infra::texture {

/** @brief 纹理资产类别常量(类别→含义的映射归本模块所有)。 */
inline constexpr infra::asset::EAssetType TextureAssetType{infra::asset::EAssetType::Texture};

/** @brief 容器纹理资产类别常量(KTX1/KTX2/DDS)。 */
inline constexpr infra::asset::EAssetType TextureContainerAssetType{
    infra::asset::EAssetType::TextureContainer};

/**
 * @brief 显式注册纹理资产集成(两个 codec + 两个源翻译器)。
 * @note 重复调用幂等(codec 注册表拒绝同类别二次注册; 翻译器注册表按 id 去重)。
 */
void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::texture
