#pragma once
// ============================================================================
// CharacterAsset.hpp — 角色聚合资产(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   角色 = 一套骨架 + 若干蒙皮网格 + 若干动画剪辑。glTF 翻译器把源文件
//   折叠为本结构后序列化为负载字节, 资产类别 = EAssetType::Skeleton(18);
//   解码器 CharacterAssetCodec 恢复原生对象。
//
// [二进制格式(SerdeBinaryEngine 后端, 小端)]
//   顶层 SerdeObject(带 schema 版本):
//     "version"  : uint (1)
//     "skeleton" : SerdeBinary(嵌套 SkeletonData 序列化字节)
//     "meshes"   : array of SerdeBinary(嵌套 SkinnedMeshData 序列化字节)
//     "clips"    : array of SerdeBinary(嵌套 AnimationClipData 序列化字节)
//   嵌套子块同样全量界内校验(各 IR 自校验), 任意输入不崩溃。
//
// [注册]
//   registerSkeletonAssetIntegration(TranslatorRegistry&, AssetCodecRegistry&)
//   是唯一注册入口(显式调用, 无静态初始化): 注册本类别的 codec 与 glTF
//   翻译器。重复注册被注册表幂等拒绝。

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/skeleton/AnimationClipData.hpp>
#include <infra/asset/skeleton/SkeletonData.hpp>
#include <infra/asset/skeleton/SkinnedMeshData.hpp>
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::asset {
class TranslatorRegistry;
} // namespace infra::asset

namespace infra::skeleton {

/**
 * @brief 角色聚合资产: 骨架 + 蒙皮网格集 + 动画剪辑集。
 */
struct PICTOR_CORE_API CharacterAsset {
    SkeletonData Skeleton;
    std::vector<SkinnedMeshData> Meshes;
    std::vector<AnimationClipData> Clips;

    /** @brief 序列化为二进制(见头注释格式); 失败返回诊断。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> serialize() const;

    /** @brief 从二进制反序列化(全量校验); 失败返回诊断。 */
    [[nodiscard]] static std::expected<CharacterAsset, std::string>
    deserialize(std::span<std::byte const> Bytes);
};

/**
 * @brief 角色聚合资产解码器(EAssetType::Skeleton): 负载 ↔ CharacterAsset。
 */
class PICTOR_CORE_API CharacterAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override;

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const& Native) override;
};

/**
 * @brief 注册本模块的资产集成(显式调用, 幂等):
 *        EAssetType::Skeleton 的 CharacterAssetCodec 与 glTF 翻译器。
 * @param Translators 翻译器注册表(实例注入)
 * @param Codecs      解码器注册表(通常为 AssetCodecRegistry::instance())
 */
PICTOR_CORE_API void registerSkeletonAssetIntegration(
    infra::asset::TranslatorRegistry& Translators, infra::asset::AssetCodecRegistry& Codecs);

} // namespace infra::skeleton
