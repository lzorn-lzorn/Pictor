// UIDependencyTests.cpp — UI 描述依赖提取步骤(ui.extract_dependencies)契约测试.

#include "TestHarness.hpp"

#include <caelum/AssetBinding.hpp>

#include <infra/asset/AssetCache.hpp>
#include <infra/asset/AssetDatabase.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace {

// 含两个 TextWidget 字体引用(其一重复, 其一在嵌套 children 内)
inline constexpr std::string_view UIDescWithFonts = R"({
  "schema": "pictor.ui/1",
  "root": {
    "type": "Canvas",
    "children": [
      { "type": "TextWidget", "text": "hello", "fontPath": "content/fonts/main.ttf" },
      { "type": "Panel", "children": [
        { "type": "TextWidget", "text": "nested", "fontPath": "content/fonts/main.ttf" },
        { "type": "TextWidget", "text": "other", "fontPath": "content/fonts/sub.otf" }
      ] }
    ]
  }
})";

[[nodiscard]] std::string makeTempDir(char const* Name)
{
    // 系统临时目录不可写(受限沙箱/ACL)时回退到工作目录相对路径 ——
    // 测试在两种环境下均可运行.
    std::filesystem::path Path =
        std::filesystem::temp_directory_path() / "pictor_asset_tests" / Name;
    try
    {
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    catch (std::filesystem::filesystem_error const&)
    {
        Path = std::filesystem::current_path() / "asset_tests_tmp" / Name;
        std::filesystem::remove_all(Path);
        std::filesystem::create_directories(Path);
    }
    return Path.string();
}

/** @brief 完整装配(翻译器 + 管线步骤 + 缓存 + 数据库)。 */
struct UIDependencyFixture {
    std::string Root = makeTempDir("ui_deps");
    TranslatorRegistry Translators;
    AssetCache Cache;
    AssetDatabase Database;
    std::unique_ptr<ImportService> Service;

    UIDependencyFixture()
    {
        caelum::ui::registerAssetIntegration(Translators, AssetCodecRegistry::instance());
        Cache.setDirectory(Root + "/cache");
        Database.setPath(Root + "/assets.db.json");
        PipelineConfig Pipelines = PipelineConfig::defaults();
        caelum::ui::registerPipelineSteps(Pipelines);
        Service = std::make_unique<ImportService>(ImportServiceConfig{
            &Translators, &Cache, &Database, std::move(Pipelines), {}});
    }

    [[nodiscard]] std::span<std::byte const> asBytes(std::string_view Text) const
    {
        return std::span<std::byte const>(
            reinterpret_cast<std::byte const*>(Text.data()), Text.size());
    }
};

} // namespace

TEST_CASE(UIDependencyStepExtractsFontReferences)
{
    UIDependencyFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(UIDescWithFonts));
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->AssetValue.type(), EAssetType::UIDesc);

    // 依赖表: main.ttf 与 sub.otf(重复引用去重; Url 相等性基于规范文本)
    CHECK_EQ(Result->AssetValue.dependencies().size(), 2u);
    bool HasMain = false;
    bool HasSub = false;
    infra::url::Url const MainUrl = infra::url::Url::parse("content/fonts/main.ttf");
    infra::url::Url const SubUrl = infra::url::Url::parse("content/fonts/sub.otf");
    for (infra::url::Url const& Dependency : Result->AssetValue.dependencies()) {
        if (Dependency == MainUrl) {
            HasMain = true;
        }
        if (Dependency == SubUrl) {
            HasSub = true;
        }
    }
    CHECK(HasMain);
    CHECK(HasSub);
}

TEST_CASE(UIDependencyStepPersistsIntoDatabase)
{
    UIDependencyFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(UIDescWithFonts));
    REQUIRE(Result.has_value());

    AssetRecord const* Record = Fixture.Database.findBySource(Result->AssetValue.url().toString());
    REQUIRE(Record != nullptr);
    CHECK_EQ(Record->Dependencies.size(), 2u);
    CHECK(Record->Dependencies[0] == infra::url::Url::parse("content/fonts/main.ttf").toString());
    CHECK(Record->Dependencies[1] == infra::url::Url::parse("content/fonts/sub.otf").toString());

    // 失效查询: 谁依赖 main.ttf → 该 UI 描述(依赖以规范文本存储)
    auto const Dependents = Fixture.Database.findDependents(
        infra::url::Url::parse("content/fonts/main.ttf").toString());
    CHECK_EQ(Dependents.size(), 1u);
    CHECK_EQ(Dependents[0]->Type, EAssetType::UIDesc);
}

TEST_CASE(UIDependencyStepNoFontsAddsNothing)
{
    UIDependencyFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    auto const Result = Fixture.Service->importBytes(
        Request, Fixture.asBytes(R"({ "schema": "pictor.ui/1", "root": { "type": "Canvas" } })"));
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->AssetValue.dependencies().size(), 0u);
}

TEST_CASE(UIDependencyStepIgnoresInvalidReferences)
{
    UIDependencyFixture Fixture;
    ImportRequest Request;
    Request.Source = infra::url::Url::parse("panel.uid");
    // 非字符串 fontPath + 数字: 忽略(诊断记录), 不影响导入
    auto const Result = Fixture.Service->importBytes(Request, Fixture.asBytes(R"({
      "schema": "pictor.ui/1",
      "root": { "type": "Canvas", "children": [
        { "type": "TextWidget", "fontPath": 42 }
      ] }
    })"));
    REQUIRE(Result.has_value());
    CHECK_EQ(Result->AssetValue.dependencies().size(), 0u);
}

TEST_CASE(UIDependencyStepRegistrationIsIdempotent)
{
    PipelineConfig Pipelines = PipelineConfig::defaults();
    uint64_t const First = [&] {
        caelum::ui::registerPipelineSteps(Pipelines);
        Pipeline const* PipelineValue = Pipelines.findFor(EAssetType::UIDesc);
        REQUIRE(PipelineValue != nullptr);
        return PipelineValue->contentHash();
    }();
    caelum::ui::registerPipelineSteps(Pipelines);   // 二次调用: 跳过
    Pipeline const* PipelineValue = Pipelines.findFor(EAssetType::UIDesc);
    REQUIRE(PipelineValue != nullptr);
    CHECK_EQ(PipelineValue->contentHash(), First);
}
