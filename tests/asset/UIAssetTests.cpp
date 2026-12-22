// UIAssetTests.cpp — UI 描述 JSON ↔ Asset 的解耦契约测试(caelum 集成).

#include "TestHarness.hpp"

#include <caelum/AssetBinding.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/widgets/Widget.hpp>

#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

// 合法 UI 描述: Canvas 根 + 一个 Button 子级(带 slot)
inline constexpr std::string_view ValidUIDesc = R"({
  "schema": "pictor.ui/1",
  "root": {
    "type": "Canvas",
    "id": "main",
    "children": [
      { "type": "Button", "id": "confirm",
        "background": [0.2, 0.4, 0.8, 1.0],
        "slot": { "position": [10, 10], "size": [120, 40] } }
    ]
  }
})";

/** @brief UI 集成装配(注册 caelum codec/翻译器/管线步骤; 无缓存/数据库)。 */
struct UIFixture {
    TranslatorRegistry Translators;
    std::unique_ptr<ImportService> Service;

    UIFixture()
    {
        caelum::ui::registerAssetIntegration(Translators, AssetCodecRegistry::instance());
        PipelineConfig Pipelines = PipelineConfig::defaults();
        caelum::ui::registerPipelineSteps(Pipelines);   // 与生产装配一致
        Service = std::make_unique<ImportService>(ImportServiceConfig{
            &Translators, nullptr, nullptr, std::move(Pipelines), {}});
    }

    [[nodiscard]] std::span<std::byte const> asBytes(std::string_view Text) const
    {
        return std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Text.data()), Text.size());
    }
};

} // namespace

TEST_CASE(UIDescJsonImportsToWidgetTree)
{
    UIFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(ValidUIDesc));
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->AssetValue.type(), EAssetType::UIDesc);

    // 资产 → 控件树(经 UIAssetCodec, 由 caelum 实现; infra 不感知 Widget)
    caelum::ui::UIWidgetTree const* Tree = Result->AssetValue.as<caelum::ui::UIWidgetTree>();
    REQUIRE(Tree != nullptr);
    REQUIRE(Tree->root() != nullptr);
    CHECK_EQ(Tree->root()->getChildCount(), 1u);
    CHECK(Tree->root()->getChildAt(0) != nullptr);
    CHECK_EQ(Tree->root()->getChildAt(0)->id(), caelum::intern("confirm"));
}

TEST_CASE(UIDescAssetTypeLivesInUINamespace)
{
    // 类别 → 含义的映射归 UI 模块: 常量在 caelum::ui 命名空间
    CHECK_EQ(caelum::ui::UIDescAssetType, EAssetType::UIDesc);
}

TEST_CASE(UIDescInvalidJsonRejected)
{
    UIFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes("{ not json"));
    CHECK(!Result.has_value());
    CHECK_EQ(Result.error().Code, EImportErrorCode::TranslateFailed);
    CHECK(Result.error().Message.find("JSON") != std::string::npos);
}

TEST_CASE(UIDescMissingSchemaRejected)
{
    UIFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(
        Request, Fixture.asBytes(R"({ "root": { "type": "Canvas" } })"));
    CHECK(!Result.has_value());
    CHECK(Result.error().Message.find("schema") != std::string::npos);
}

TEST_CASE(UIDescUnknownSchemaWarnsAndContinues)
{
    UIFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(R"({
      "schema": "pictor.ui/99",
      "root": { "type": "Canvas" }
    })"));
    REQUIRE(Result.has_value());   // 未知版本: 告警继续(与 UILoader 语义一致)
    bool HasSchemaWarning = false;
    for (std::string const& Diagnostic : Result->Diagnostics) {
        if (Diagnostic.find("未知 schema") != std::string::npos) {
            HasSchemaWarning = true;
        }
    }
    CHECK(HasSchemaWarning);
}

TEST_CASE(UIDescDecodeFailureIsExplicit)
{
    // 绕过翻译器注入非法负载: 解码失败状态显式(State=Failed, error 非空)
    std::vector<std::byte> const Garbage = {std::byte{'x'}};
    Asset AssetValue = Asset::fromBytes(infra::url::Url::parse("panel.uid"), EAssetType::UIDesc, Garbage);
    CHECK(AssetValue.as<caelum::ui::UIWidgetTree>() == nullptr);
    CHECK(AssetValue.state() == EAssetState::Failed);
    CHECK(!AssetValue.error().empty());
}

TEST_CASE(UIDescUnknownWidgetTypeSkipsNodeWithWarning)
{
    // 未知控件类型: UILoader 降级(告警 + 跳过节点), 导入本身成功
    UIFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(R"({
      "schema": "pictor.ui/1",
      "root": { "type": "Canvas", "children": [ { "type": "NoSuchWidget" } ] }
    })"));
    REQUIRE(Result.has_value());
    caelum::ui::UIWidgetTree const* Tree = Result->AssetValue.as<caelum::ui::UIWidgetTree>();
    REQUIRE(Tree != nullptr);
    CHECK(Tree->root() != nullptr);
    CHECK_EQ(Tree->root()->getChildCount(), 0u);   // 未知节点被跳过
    bool HasUnknownWarning = false;
    for (std::string const& Warning : Tree->warnings()) {
        if (Warning.find("未知控件类型") != std::string::npos) {
            HasUnknownWarning = true;
        }
    }
    CHECK(HasUnknownWarning);
}

TEST_CASE(UIWidgetTreeReleaseRequiresExclusiveOwnership)
{
    // 独占 → 成功移交; 有共享副本 → 拒绝移交(无复制语义)
    auto Impl = std::make_shared<caelum::ui::UIWidgetTree::Impl>();
    Impl->Root = std::make_unique<caelum::ui::CanvasPanel>();
    caelum::ui::UIWidgetTree Tree{std::move(Impl)};   // 独占: use_count == 1
    CHECK(Tree.releaseRoot() != nullptr);
    CHECK(Tree.root() == nullptr);          // 树已被移空

    auto Impl2 = std::make_shared<caelum::ui::UIWidgetTree::Impl>();
    Impl2->Root = std::make_unique<caelum::ui::CanvasPanel>();
    caelum::ui::UIWidgetTree Shared{std::move(Impl2)};
    caelum::ui::UIWidgetTree Copy = Shared;   // use_count == 2
    CHECK(Shared.releaseRoot() == nullptr);   // 有副本: 拒绝
    CHECK(Shared.root() != nullptr);
}
