// AssetBinding.cpp — caelum UI 描述资产集成实现.
//
// 转换链(资产 → 控件树):
//   Asset(UiDesc, 负载 = "pictor.ui/1" JSON 文本) → SerdeJsonEngine → ADT
//   → UiLoader::load → UiWidgetTree(独占 unique_ptr<Widget> + 告警).
// 导入方向(JSON 文本 → Asset): UiDescTranslator 校验 JSON 可解析 + schema
// 自描述, 通过后保留原始文本为负载(解码时再建树, 与 UiLoader 语义一致).

#include <caelum/AssetBinding.hpp>

#include <caelum/UiLoader.hpp>

#include <infra/asset/ImportError.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/serde/SerdeJsonEngine.hpp>

#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

namespace caelum::ui {

namespace {

inline constexpr std::string_view UiSchema = "pictor.ui/1";

/**
 * @brief UiDesc 解码器: JSON 文本负载 → UiWidgetTree。
 */
class UiAssetCodec final : public infra::asset::IAssetCodec {
public:
    std::expected<infra::Any, std::string> decode(infra::asset::Asset const& InAsset) override
    {
        std::string_view const Text(
            reinterpret_cast<char const*>(InAsset.bytes().data()), InAsset.bytes().size());

        infra::SerdeADT Adt;
        try {
            infra::SerdeJsonEngine Engine;
            Adt = Engine.parse(Text);
        } catch (std::exception const& E) {
            return std::unexpected(std::string("ui decode: JSON 解析失败: ") + E.what());
        }

        auto Loaded = UiLoader::load(Adt);
        if (!Loaded) {
            return std::unexpected("ui decode: " + Loaded.error());
        }

        auto Tree = std::make_shared<UiWidgetTree::Impl>();
        Tree->Root = std::move(Loaded->Root);
        Tree->Warnings = std::move(Loaded->Warnings);
        return infra::Any(std::in_place_type_t<UiWidgetTree>(), UiWidgetTree{std::move(Tree)});
    }

    std::expected<std::vector<std::byte>, std::string>
    encode(infra::Any const&) override
    {
        return std::unexpected("ui encode: 控件树 → 描述文本未实现(v1)");
    }
};

/**
 * @brief UI 描述源翻译器: JSON 文本 → Asset(UiDesc, 原样负载)。
 * 类别判定靠导入上下文(扩展名 .uid/.ui); JSON 内的 "schema" 只做负载级
 * 自描述校验(缺失 → 拒绝; 未知版本 → 告警继续, 与 UiLoader 语义一致)。
 */
class UiDescTranslator final : public infra::asset::ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "ui.caellum";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::asset::Url const& Source,
                               std::span<std::byte const> HeadBytes) const noexcept override
    {
        (void)HeadBytes;   // JSON 无可靠魔数(允许前导空白), 按扩展名认领
        std::string_view const Path = Source.path();
        size_t const Dot = Path.find_last_of('.');
        if (Dot == std::string_view::npos) {
            return false;
        }
        std::string_view const Ext = Path.substr(Dot + 1);
        for (std::string_view const Candidate : {std::string_view{"uid"}, std::string_view{"ui"}}) {
            if (Ext.size() != Candidate.size()) {
                continue;
            }
            bool Match = true;
            for (size_t Index = 0; Index < Ext.size(); ++Index) {
                char Left = Ext[Index];
                char Right = Candidate[Index];
                if (Left >= 'A' && Left <= 'Z') {
                    Left = static_cast<char>(Left - 'A' + 'a');
                }
                if (Right >= 'A' && Right <= 'Z') {
                    Right = static_cast<char>(Right - 'A' + 'a');
                }
                if (Left != Right) {
                    Match = false;
                    break;
                }
            }
            if (Match) {
                return true;
            }
        }
        return false;
    }

    std::expected<infra::asset::Asset, infra::asset::ImportError>
    translate(infra::asset::Url Source, std::span<std::byte const> Bytes,
              infra::asset::TranslateContext const& Context) override
    {
        if (Bytes.size() > Context.Limits.MaxTextBytes) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::LimitExceeded,
                infra::asset::EImportStage::Translate,
                "ui: source exceeds MaxTextBytes"));
        }
        std::string_view const Text(
            reinterpret_cast<char const*>(Bytes.data()), Bytes.size());

        infra::SerdeADT Adt;
        try {
            infra::SerdeJsonEngine Engine;
            Adt = Engine.parse(Text);
        } catch (std::exception const& E) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::TranslateFailed,
                infra::asset::EImportStage::Translate,
                std::string("ui: JSON 解析失败: ") + E.what()));
        }
        if (!Adt.isObject()) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::TranslateFailed,
                infra::asset::EImportStage::Translate,
                "ui: 顶层必须为对象"));
        }
        infra::SerdeADT const* Schema = Adt.find("schema");
        if (!Schema || !Schema->isString()) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::TranslateFailed,
                infra::asset::EImportStage::Translate,
                "ui: 缺少 \"schema\" 自描述"));
        }
        if (Schema->asString() != UiSchema) {
            Context.Diagnostics.push_back(
                "ui: 未知 schema \"" + Schema->asString() + "\"(按 " + std::string(UiSchema)
                + " 继续; 未知字段将被忽略)");
        }
        Context.Diagnostics.push_back("ui: 描述文本校验通过");
        return infra::asset::Asset::fromBytes(
            std::move(Source), infra::asset::EAssetType::UiDesc, Bytes);
    }
};

} // namespace

void registerAssetIntegration(infra::asset::TranslatorRegistry& Translators,
                              infra::asset::AssetCodecRegistry& Codecs)
{
    // 每类独立实例(注册表持有所有权); 重复调用被注册表拒绝 → 幂等。
    Codecs.registerCodec(UiDescAssetType, std::make_unique<UiAssetCodec>());
    Translators.add(std::make_unique<UiDescTranslator>());
}

// ============================ 管线步骤 =======================================

namespace {

inline constexpr size_t MaxWalkDepth = 64;

/**
 * @brief ui.extract_dependencies: 遍历 UI 描述 ADT, 把 "fontPath" 等引用
 *        提取为资产依赖(Asset::addDependency → 依赖表 → 数据库失效查询)。
 *        确定性: 文档序(JSON 对象保持插入顺序); 重复引用幂等去重。
 */
class UiDependencyStep final : public infra::asset::IPipelineStep {
public:
    [[nodiscard]] std::string_view stepId() const noexcept override
    {
        return "ui.extract_dependencies";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    std::expected<void, infra::asset::ImportError>
    run(infra::asset::Asset& AssetValue, infra::asset::PipelineContext const& Context) override
    {
        if (AssetValue.type() != UiDescAssetType) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::StepFailed, infra::asset::EImportStage::Pipeline,
                "ui.extract_dependencies: 类别不适用"));
        }
        std::string_view const Text(
            reinterpret_cast<char const*>(AssetValue.bytes().data()), AssetValue.bytes().size());
        infra::SerdeADT Adt;
        try {
            infra::SerdeJsonEngine Engine;
            Adt = Engine.parse(Text);
        } catch (std::exception const& E) {
            return std::unexpected(infra::asset::makeImportError(
                infra::asset::EImportErrorCode::StepFailed, infra::asset::EImportStage::Pipeline,
                std::string("ui.extract_dependencies: JSON 解析失败: ") + E.what()));
        }

        size_t Extracted = 0;
        walkValue(Adt, 0, Extracted, AssetValue, Context);
        Context.Diagnostics.push_back(
            "ui.extract_dependencies: 提取依赖 " + std::to_string(Extracted) + " 条");
        return {};
    }

private:
    static void walkValue(infra::SerdeADT const& Value, size_t Depth, size_t& Extracted,
                          infra::asset::Asset& AssetValue,
                          infra::asset::PipelineContext const& Context)
    {
        if (Depth > MaxWalkDepth) {
            return;
        }
        if (Value.isObject()) {
            for (auto const& [Key, Item] : Value.asObject()) {
                if (Key == "fontPath" && Item.isString() && !Item.asString().empty()) {
                    infra::asset::Url const Dependency =
                        infra::asset::Url::parse(Item.asString());
                    if (!Dependency.isValid()) {
                        Context.Diagnostics.push_back(
                            "ui.extract_dependencies: 无效字体引用已忽略: " + Item.asString());
                        continue;
                    }
                    if (Extracted >= Context.Limits.MaxDependencies) {
                        Context.Diagnostics.push_back(
                            "ui.extract_dependencies: 依赖数超过上限, 停止提取");
                        return;
                    }
                    auto const Added = AssetValue.addDependency(Dependency);
                    if (Added) {
                        ++Extracted;
                    } else {
                        Context.Diagnostics.push_back(
                            "ui.extract_dependencies: 依赖追加失败: " + Added.error());
                    }
                } else {
                    walkValue(Item, Depth + 1, Extracted, AssetValue, Context);
                }
            }
        } else if (Value.isArray()) {
            for (infra::SerdeADT const& Item : Value.asArray()) {
                walkValue(Item, Depth + 1, Extracted, AssetValue, Context);
            }
        }
    }
};

} // namespace

void registerPipelineSteps(infra::asset::PipelineConfig& Pipelines)
{
    if (Pipelines.findFor(UiDescAssetType) != nullptr) {
        return;   // 首注生效(幂等)
    }
    infra::asset::Pipeline UiPipeline;
    UiPipeline.setPipelineId("ui.v1");
    UiPipeline.addStep(std::make_unique<UiDependencyStep>());
    Pipelines.PerType.emplace_back(UiDescAssetType, std::move(UiPipeline));
}

} // namespace caelum::ui
