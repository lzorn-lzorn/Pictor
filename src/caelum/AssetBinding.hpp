// AssetBinding.hpp — caelum UI 描述与 infra::asset 的显式集成点(caelum/ui).
//
// 解耦契约(与 infra/asset 的通信设计):
//   * infra::asset 不包含任何 UI 类型; 类别→含义的映射常量
//     (UIDescAssetType)与解码产物(UIWidgetTree)声明在 caelum::ui 命名空间;
//   * 转换(资产 → 控件树)只发生在 UIAssetCodec::decode, 由 caelum 实现;
//   * 注册经 registerAssetIntegration 显式执行(引擎引导/测试调用),
//     不依赖静态初始化顺序。
//
// JSON 负载格式: { "schema": "pictor.ui/1", "root": { "type", "id",
// "children", "slot", ...字段 } }(字段表见 UIWidgetRegistry)。

#pragma once

#include <caelum/widgets/Widget.hpp>

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <memory>
#include <string>
#include <vector>

namespace caelum::ui {

/** @brief UI 描述资产类别(类别→含义的映射归 UI 模块所有)。 */
inline constexpr infra::asset::EAssetType UIDescAssetType{infra::asset::EAssetType::UIDesc};

/**
 * @brief UI 描述资产的解码产物: 控件树根 + 加载告警。
 * @note infra::Any 要求可拷贝: 树经 shared_ptr<Impl> 共享(Impl 内 unique_ptr
 *       持树)。挂接 UIRoot 时经 releaseRoot() 在**独占引用**下移出唯一
 *       所有权, 避免双属主; 非独占返回 nullptr(调用方应减少共享副本)。
 */
struct UIWidgetTree {
    struct Impl {
        std::unique_ptr<Widget> Root;
        std::vector<std::string> Warnings;
    };
    std::shared_ptr<Impl> Data;

    [[nodiscard]] Widget* root() const noexcept { return Data ? Data->Root.get() : nullptr; }
    [[nodiscard]] std::vector<std::string> const& warnings() const noexcept
    {
        static std::vector<std::string> const Empty;
        return Data ? Data->Warnings : Empty;
    }

    /** @brief 独占时移交唯一所有权(供 UIRoot::attachChild); 非独占返回 nullptr。 */
    [[nodiscard]] std::unique_ptr<Widget> releaseRoot() noexcept
    {
        if (!Data || !Data->Root) {
            return nullptr;
        }
        if (Data.use_count() > 1) {
            return nullptr;   // 还有共享副本: 拒绝移交(无复制语义)
        }
        return std::move(Data->Root);
    }
};

/**
 * @brief 显式注册 UI 描述资产集成(codec + 源翻译器)。
 * @note 重复调用幂等(codec 注册表拒绝同类别二次注册; 翻译器注册表按 id 去重)。
 */
PICTOR_CORE_API void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                                              infra::asset::AssetCodecRegistry& Codecs);

/**
 * @brief 把 UI 描述资产的管线步骤注册进 PipelineConfig(引擎/测试引导时调用)。
 * @note 首注生效: 目标配置中已存在 UIDesc 管线时跳过(幂等)。当前步骤集:
 *       ui.extract_dependencies —— 提取描述内 "fontPath" 等引用为资产依赖
 *       (写入依赖表 → 数据库依赖查询/失效自动生效)。
 */
PICTOR_CORE_API void registerPipelineSteps(infra::asset::PipelineConfig& Pipelines);

} // namespace caelum::ui
