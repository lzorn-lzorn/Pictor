#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// ValidateMeshStep.hpp — 网格/场景校验步骤(infra/asset 模块)
// ============================================================================
//
// [职责]
//   策略层的参考实现: 对 Mesh/Scene 资产解码中间表示并校验几何不变量
//   (索引越界、非有限值、空几何、索引数非 3 的倍数)。任何违反 → 导入失败
//   (StepFailed), 不允许坏几何进入缓存与运行时。
//
// [确定性] 纯只读校验(解码缓存副作用不改变负载字节), 同输入必同结果。

#include <infra/asset/pipeline/IPipelineStep.hpp>

namespace infra::asset {

class PICTOR_CORE_API ValidateMeshStep final : public IPipelineStep {
public:
    [[nodiscard]] std::string_view stepId() const noexcept override
    {
        return "mesh.validate";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    std::expected<void, ImportError> run(Asset& AssetValue,
                                         PipelineContext const& Context) override;
};

} // namespace infra::asset
