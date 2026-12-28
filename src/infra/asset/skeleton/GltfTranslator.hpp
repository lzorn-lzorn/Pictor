#pragma once
// ============================================================================
// GltfTranslator.hpp — glTF 角色翻译器(infra/asset/skeleton 模块)
// ============================================================================
//
// [职责]
//   把 glTF 2.0 源(.gltf 文本 JSON / .glb 二进制容器)翻译为角色聚合资产
//   (EAssetType::Skeleton, 负载 = 序列化 CharacterAsset)。解析经外部库
//   tinygltf v3(C API, external/tinygltf/tiny_gltf_v3.h), 仅使用其解析
//   结果结构, 不加载图像(images_as_is), 不启用文件系统回调 —— 外部
//   引用的 buffer/image URI 会被 tinygltf 显式拒绝(错误值通道)。
//
// [v1 映射规则]
//   * 第一个 skin → SkeletonData: 骨骼顺序 = joints 数组顺序; 骨骼名取
//     节点名(缺省 "bone<i>"); 父索引 = 关节节点父节点在 joints 中的
//     位置(不在则为 -1); 绑定姿态 v1 恒为单位 TRS; inverseBindMatrices
//     参与解析与范围校验, 但 v1 不并入 IR;
//   * 第一个同时具备 POSITION + JOINTS_0 + WEIGHTS_0 的网格 primitive →
//     SkinnedMeshData(NORMAL/TEXCOORD_0 缺省补零; JOINTS_0 支持
//     u8/u16, 超出 u8 范围钳制并记诊断; WEIGHTS_0 支持 float 与
//     normalized u8/u16); 顶点/索引计数遵守 ResourceLimits;
//   * 每个 animation → AnimationClipData: translation/rotation/scale
//     通道; LINEAR 原样保留, STEP 展开为"保持段"(前一值复制到下一键前
//     1e-4 段长处), CUBICSPLINE v1 不支持(诊断后跳过该通道); 目标节点
//     不是关节的通道跳过并记诊断; Duration = 该剪辑全部关键帧最大时间。
//
// [安全]
//   入口自检 MaxSourceBytes; 解析期检查 stop_token; tinygltf 全量索引/
//   范围校验(validate_indices/validate_ranges 开启); 所有读访问器路径
//   复检边界; 诊断上限截断。翻译器无静态可变状态, 可重入。

#include <infra/asset/translators/ITranslator.hpp>
#include <infra/common/Export.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace infra::skeleton {

/**
 * @brief glTF 2.0 → CharacterAsset 翻译器(认领 .gltf/.glb 或 'glTF' 魔数)。
 */
class PICTOR_CORE_API GltfTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view getTranslatorId() const noexcept override
    {
        return "gltf.character";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override;

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override;
};

} // namespace infra::skeleton
