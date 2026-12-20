#pragma once
// ============================================================================
// AssetBinding.hpp — infra::texture 与 infra::asset 的显式集成点(infra/texture)
// ============================================================================
//
// [解耦方向] 与 infra::image 的 AssetBinding 同构:
//   infra::asset 不依赖任何容器/解码知识; 本文件把"容器纹理"能力以显式
//   注册注入资产系统(类别常量归本模块所有, 引擎/测试引导时调用)。
//
// [导入模式] 由 ImportSettings::TextureMode 决定:
//   PassThrough(缺省)  — 负载 = 原始容器字节(结构校验后透传);
//   TranscodeRgba8      — KTX2 basis 超压缩 → 非超压缩 RGBA8 KTX2 重写;
//                         KTX1/DDS/块压缩非 basis 数据 → Unsupported。

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/translators/ITranslator.hpp>

namespace infra::texture {

/** @brief 容器纹理资产类别(类别→含义的映射归本模块所有)。 */
inline constexpr infra::asset::EAssetType TextureContainerAssetType{
    infra::asset::EAssetType::TextureContainer};

/**
 * @brief 显式注册容器纹理资产集成(codec + 源翻译器)。
 * @note 重复调用幂等(codec 注册表拒绝同类别二次注册; 翻译器注册表按 id 去重)。
 */
void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::texture
