// ============================================================================
// TypedSettingsTests.cpp — 分域类型化设置与多产物导入(资产图核心)契约测试
// ============================================================================
//
// 覆盖: 类型化设置挂载/覆盖/读取/哈希稳定性(键序无关) / 管线步骤发射
// 附加产物 → ImportService 打包、缓存、入库 / 缓存命中只恢复主产物。

#include "TestHarness.hpp"

#include <infra/asset/ImportService.hpp>
#include <infra/asset/TypedSettings.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/translators/ITranslator.hpp>
#include <infra/reflect/Producer.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace infra::asset;

namespace typedsets {

/** @brief 分域预设样例(经反射与 serde 通用转换)。 */
struct CookPreset {
    int32_t MaxSize = 0;
    double Quality = 0.0;
    std::string Label;

    bool operator==(CookPreset const&) const = default;

    REFL_TYPE(CookPreset, "typedsets",
        MODULE_NAME("test.cookpreset"),
        FIELD("maxSize", &reflect_self::MaxSize, FN_PARAMS()),
        FIELD("quality", &reflect_self::Quality, FN_PARAMS()),
        FIELD("label", &reflect_self::Label, FN_PARAMS()))
};

} // namespace typedsets

namespace {

/** @brief 直通翻译器: 认领 .rawtest, 负载 = 源字节。 */
class RawTestTranslator final : public ITranslator {
public:
    [[nodiscard]] std::string_view translatorId() const noexcept override
    {
        return "raw.test";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    [[nodiscard]] bool handles(infra::Url const& Source,
                               std::span<std::byte const>) const noexcept override
    {
        std::string_view const Path = Source.path();
        return Path.size() >= 8 && Path.substr(Path.size() - 8) == ".rawtest";
    }

    std::expected<Asset, ImportError>
    translate(infra::Url Source, std::span<std::byte const> Bytes,
              TranslateContext const& Context) override
    {
        if (Bytes.size() > Context.Limits.MaxSourceBytes) {
            return std::unexpected(makeImportError(
                EImportErrorCode::LimitExceeded, EImportStage::Translate,
                "raw.test: 超限"));
        }
        return Asset::fromBytes(std::move(Source), EAssetType::Unknown, Bytes);
    }
};

/** @brief 附加产物步骤: 从主产物派生两个附带产物(各带类型化依赖)。 */
class EmitByProductsStep final : public IPipelineStep {
public:
    [[nodiscard]] std::string_view stepId() const noexcept override
    {
        return "test.emit_byproducts";
    }

    [[nodiscard]] uint32_t version() const noexcept override { return 1; }

    std::expected<void, ImportError> run(Asset& AssetValue,
                                         PipelineContext const& Context) override
    {
        if (!Context.Products) {
            return std::unexpected(makeImportError(
                EImportErrorCode::StepFailed, EImportStage::Pipeline,
                "test.emit_byproducts: 无附加产物槽"));
        }
        // 附带产物 1: 描述(依赖主产物)
        Asset Descriptor = Asset::fromBytes(
            AssetValue.url(), EAssetType::Unknown,
            std::span<std::byte const>{reinterpret_cast<std::byte const*>("desc"), 4});
        [[maybe_unused]] auto Dep =
            Descriptor.addDependency(AssetValue.url(), EAssetDependencyRole::Generic, 0);
        // 附带产物 2: 索引(依赖附带产物 1)
        Asset Index = Asset::fromBytes(
            AssetValue.url(), EAssetType::Unknown,
            std::span<std::byte const>{reinterpret_cast<std::byte const*>("idx"), 3});
        [[maybe_unused]] auto Dep2 =
            Index.addDependency(AssetValue.url(), EAssetDependencyRole::AtlasRegion, 0);
        Context.Products->push_back(std::move(Descriptor));
        Context.Products->push_back(std::move(Index));
        Context.Diagnostics.push_back("test.emit_byproducts: 发射 2 个附带产物");
        return {};
    }
};

} // namespace

TEST_CASE(TypedSettingRoundtripAndCover)
{
    ImportSettings Settings;
    CHECK(findTypedSetting(Settings, "cook") == nullptr);

    typedsets::CookPreset const Preset{1024, 0.75, "hero"};
    setTypedSetting(Settings, "cook", Preset);
    REQUIRE(findTypedSetting(Settings, "cook") != nullptr);

    std::expected<typedsets::CookPreset, std::string> Back =
        getTypedSetting<typedsets::CookPreset>(Settings, "cook");
    REQUIRE(Back.has_value());
    CHECK(*Back == Preset);

    // 覆盖: 同键替换
    typedsets::CookPreset const Updated{2048, 0.5, "vfx"};
    setTypedSetting(Settings, "cook", Updated);
    std::expected<typedsets::CookPreset, std::string> Recovered =
        getTypedSetting<typedsets::CookPreset>(Settings, "cook");
    REQUIRE(Recovered.has_value());
    CHECK(*Recovered == Updated);
    CHECK_EQ(Settings.Extra.size(), 1u);

    // 缺失键 → 诊断
    auto Missing = getTypedSetting<typedsets::CookPreset>(Settings, "absent");
    CHECK(!Missing.has_value());
}

TEST_CASE(TypedSettingAffectsContentHashOrderIndependent)
{
    typedsets::CookPreset const Preset{1024, 0.75, "hero"};

    ImportSettings First;
    setTypedSetting(First, "cook", Preset);
    setTypedSetting(First, "mesh", Preset);
    ImportSettings Second;
    setTypedSetting(Second, "mesh", Preset);
    setTypedSetting(Second, "cook", Preset);
    CHECK_EQ(First.contentHash(), Second.contentHash());   // 键序无关

    ImportSettings Changed;
    typedsets::CookPreset const Different{2048, 0.75, "hero"};
    setTypedSetting(Changed, "cook", Different);
    setTypedSetting(Changed, "mesh", Preset);
    CHECK(Changed.contentHash() != First.contentHash());   // 值变化换哈希
}

TEST_CASE(ImportServiceCommitsByProducts)
{
    // 组装: 直通翻译器 + Unknown 类别管线(发射步骤) + 缓存 + 数据库
    TranslatorRegistry Translators;
    Translators.add(std::make_unique<RawTestTranslator>());
    Pipeline PipelineValue;
    PipelineValue.setPipelineId("rawtest.byproducts");
    PipelineValue.addStep(std::make_unique<EmitByProductsStep>());
    PipelineConfig Pipelines;
    Pipelines.PerType.emplace_back(EAssetType::Unknown, std::move(PipelineValue));
    AssetCache Cache;
    Cache.setDirectory("asset_tests_tmp/byproducts_cache");
    AssetDatabase Database;
    Database.setPath("asset_tests_tmp/byproducts.db.json");
    ImportService Service(ImportServiceConfig{
        &Translators, &Cache, &Database, std::move(Pipelines), {}});

    std::byte const SourceBytes[] = {std::byte{'m'}, std::byte{'a'}, std::byte{'i'},
                                     std::byte{'n'}};
    ImportRequest Request;
    Request.Source = infra::Url::parse("content/main.rawtest");
    auto Imported = Service.importBytes(Request, SourceBytes);
    REQUIRE(Imported.has_value());
    CHECK(Imported->isOk());
    CHECK_EQ(Imported->ByProducts.size(), 2u);
    CHECK(Imported->ByProducts[0].dependencies().size() == 1);
    CHECK_EQ(Imported->ByProducts[1].dependencies()[0].Role, EAssetDependencyRole::AtlasRegion);

    // 主产物 + 2 附带产物全部入库(同一来源三条记录, 缓存键互异)
    CHECK_EQ(Database.size(), 3u);
    std::vector<AssetRecord> const Records = Database.snapshot();
    CHECK(Records[0].CacheKeyValue != Records[1].CacheKeyValue);
    CHECK(Records[1].CacheKeyValue != Records[2].CacheKeyValue);
    for (AssetRecord const& Record : Records) {
        auto Blob = Cache.load(Record.CacheKeyValue);
        CHECK(Blob.has_value());
        auto Unpacked = Asset::unpack(*Blob);
        CHECK(Unpacked.has_value());
        CHECK(Unpacked->type() == Record.Type);
    }

    // 同源二次导入: 主产物缓存命中, 附带产物不随缓存恢复(v1 语义)
    ImportService Second(ImportServiceConfig{
        &Translators, &Cache, &Database, {}, {}});
    auto Hit = Second.importBytes(Request, SourceBytes);
    REQUIRE(Hit.has_value());
    CHECK(Hit->CacheHit);
    CHECK_EQ(Hit->ByProducts.size(), 0u);
}
