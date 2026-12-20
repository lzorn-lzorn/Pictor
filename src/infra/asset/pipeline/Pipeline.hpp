#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// Pipeline.hpp — 导入策略栈: 有序步骤的可组合容器(infra/asset 模块)
// ============================================================================
//
// [组合]
//   一个 Pipeline = 一组按序执行的 IPipelineStep。步骤顺序即语义顺序:
//   前一步的输出(可能就地修改 Asset)是后一步的输入。空管线合法(直通)。
//
// [缓存键]
//   contentHash() 对步骤序列(id + 版本)做规范序列化哈希 —— 步骤增删/版本
//   升级自动改变哈希 → 旧缓存产物失效, 无需人工清理。
//
// [确定性与可复现]
//   步骤必须确定性(见 IPipelineStep.hpp); Pipeline 本身只做顺序执行与
//   错误传播(首错即停), 不引入任何非确定行为。

#include <infra/asset/pipeline/IPipelineStep.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace infra::asset {

class PICTOR_CORE_API Pipeline {
public:
    Pipeline() = default;
    Pipeline(Pipeline const&) = delete;
    Pipeline& operator=(Pipeline const&) = delete;
    Pipeline(Pipeline&&) = default;
    Pipeline& operator=(Pipeline&&) = default;

    /** @brief 管线身份(诊断与预设名用; 缓存键取 contentHash)。 */
    [[nodiscard]] std::string_view pipelineId() const noexcept { return PipelineId; }
    void setPipelineId(std::string Id) { PipelineId = std::move(Id); }

    void addStep(std::unique_ptr<IPipelineStep> Step);
    [[nodiscard]] size_t stepCount() const noexcept { return Steps.size(); }

    /** @brief 步骤序列(stepId + version)的内容哈希 —— 缓存键分量。 */
    [[nodiscard]] uint64_t contentHash() const;

    /** @brief 顺序执行; 首错即停(Stage=Pipeline), 诊断写入 Context.Diagnostics。 */
    std::expected<void, ImportError> run(Asset& AssetValue, PipelineContext const& Context) const;

private:
    std::string PipelineId{"default"};
    std::vector<std::unique_ptr<IPipelineStep>> Steps;
};

/**
 * @brief 各资产类别的管线组合(v1 代码组装; 数据驱动预设为后续里程碑)。
 *  单所有者: 不可拷贝, 仅移动(步骤持 unique_ptr)。
 */
struct PICTOR_CORE_API PipelineConfig {
    PipelineConfig() = default;
    PipelineConfig(PipelineConfig const&) = delete;
    PipelineConfig& operator=(PipelineConfig const&) = delete;
    PipelineConfig(PipelineConfig&&) = default;
    PipelineConfig& operator=(PipelineConfig&&) = default;

    /** @brief 缺省组合(Mesh/Scene 各带校验步骤)。 */
    [[nodiscard]] static PipelineConfig defaults();

    /** @brief 按类别查管线; 无步骤 = nullptr(直通)。 */
    [[nodiscard]] Pipeline const* findFor(EAssetType Type) const noexcept;

    std::vector<std::pair<EAssetType, Pipeline>> PerType;
};

} // namespace infra::asset
