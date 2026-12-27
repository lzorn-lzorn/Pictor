#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// IPipelineStep.hpp — 导入策略步骤: 纯策略, 只认 Asset 与设置(infra/asset)
// ============================================================================
//
// [职责边界]
//   步骤是"策略"的唯一载体: 校验、变换、提取依赖等导入决策全部以步骤表达,
//   组合为 Pipeline(见 Pipeline.hpp)。步骤不感知源格式 —— 它面对的是翻译
//   后的 Asset(必要时经 as<T>() 解码中间表示)。同一源文件在不同预设下
//   产生不同结果, 由"设置哈希 + 管线哈希"进入缓存键保证(见 ImportService)。
//
// [契约]
//   run 成功 = 资产有效且可继续下游; 失败 = ImportError{StepFailed, ...}
//   (诊断写入 Context.Diagnostics)。步骤必须是确定性的: 禁止读墙钟/随机数/
//   指针序; 重复执行同一输入必须产生同一结果与同一诊断序列。

#include <infra/asset/Asset.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

/** @brief 步骤上下文(只读引用; 由 ImportService 构造)。 */
struct PipelineContext {
    ImportSettings const& Settings;
    ResourceLimits const& Limits;
    std::vector<std::string>& Diagnostics;
    /** @brief 附加产物槽: 步骤可发射额外资产(图集描述/LOD 链/动画剪辑…),
     *        ImportService 一并打包/缓存/入库(空指针 = 无发射器)。 */
    std::vector<Asset>* Products{nullptr};
};

class PICTOR_CORE_API IPipelineStep {
public:
    virtual ~IPipelineStep() = default;

    /** @brief 步骤身份(缓存键分量; 保持稳定, 如 "mesh.validate")。 */
    [[nodiscard]] virtual std::string_view stepId() const noexcept = 0;

    /** @brief 语义版本(校验规则/输出变化必须递增; 缓存键分量)。 */
    [[nodiscard]] virtual uint32_t version() const noexcept = 0;

    /** @brief 执行步骤; 失败返回 ImportError(Stage=Pipeline)。 */
    virtual std::expected<void, ImportError> run(Asset& AssetValue,
                                                 PipelineContext const& Context) = 0;
};

} // namespace infra::asset
