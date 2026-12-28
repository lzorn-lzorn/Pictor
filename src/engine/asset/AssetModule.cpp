// AssetModule.cpp — 引擎侧资产模块实现(组装与集成注册).

#include <engine/asset/AssetModule.hpp>

#include <caelum/AssetBinding.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/audiocook/AudioAssetBinding.hpp>
#include <infra/asset/datatable/AssetBinding.hpp>
#include <infra/asset/skeleton/CharacterAsset.hpp>
#include <infra/asset/texture/AssetBinding.hpp>
#include <infra/asset/translators/MtlTranslator.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>

#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace pictor {

namespace {

/**
 * @brief 组装服务配置: 基础管线 + 各业务模块注册的策略步骤。
 *        (设置/管线组合归各模块所有: caelum 注册 UI 描述的依赖提取步骤)
 */
[[nodiscard]] infra::asset::ImportServiceConfig buildServiceConfig(
    infra::asset::TranslatorRegistry* Translators, infra::asset::AssetCache* Cache,
    infra::asset::AssetDatabase* Database)
{
    infra::asset::PipelineConfig Pipelines = infra::asset::PipelineConfig::defaults();
    caelum::ui::registerPipelineSteps(Pipelines);
    return infra::asset::ImportServiceConfig{
        Translators, Cache, Database, std::move(Pipelines), {}};
}

} // namespace

AssetModule::AssetModule()
    : Importer(buildServiceConfig(&Translators, &Cache, &Database))
{
    // 显式注册(顺序即询问顺序): 引擎自导入(PAS1 魔数优先) → OBJ → MTL →
    // 纹理(源图 + 容器, 单一集成) → UI。
    Translators.add(std::make_unique<infra::asset::PasTranslator>());
    Translators.add(std::make_unique<infra::asset::ObjTranslator>());
    Translators.add(std::make_unique<infra::asset::MtlTranslator>());
    infra::texture::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::audio::registerAudioAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::datatable::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::skeleton::registerSkeletonAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    caelum::ui::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    // 载入既有导入数据库(缺省路径; 文件不存在 = 空库, 不视为错误):
    // 跨进程增量缓存命中依赖此记录(ImportService 提交时已落盘)。
    [[maybe_unused]] auto Loaded = Database.load();
}

AssetModule::~AssetModule() = default;

AssetModule& AssetModule::self() noexcept
{
    static AssetModule Instance;   // 首次访问触发构造(注册集成)
    return Instance;
}

void AssetModule::setRootDirectory(std::string_view Directory)
{
    std::string const Root(Directory);
    // 生成物(缓存/账本)统一归 intermediate/(devnote 约定, 且 .gitignore 已覆盖)
    Cache.setDirectory(Root + "/intermediate/cache/assets");
    Database.setPath(Root + "/intermediate/assets.db.json");
    // 新根目录下重新载入(文件不存在 = 空库; 旧内存记录已被 put 语义覆盖亦可)
    [[maybe_unused]] auto Loaded = Database.load();
}

std::expected<infra::asset::Asset, infra::asset::ImportError>
AssetModule::importAndRegister(std::string_view Path,
                               infra::asset::ImportSettings const& Settings)
{
    infra::asset::ImportRequest Request;
    Request.Source = infra::Url::fromFile(Path);
    Request.Settings = Settings;
    auto Imported = Importer.importFile(Request);
    if (!Imported) {
        return std::unexpected(std::move(Imported.error()));
    }
    infra::asset::AssetHandle const Handle =
        Manager.registerOrGet(std::move(Imported->AssetValue));
    if (std::optional<infra::asset::Asset> const Registered = Manager.asset(Handle)) {
        return *Registered;
    }
    return std::unexpected(infra::asset::ImportError{ .Code = infra::asset::EImportErrorCode::InvalidInput, .Stage = infra::asset::EImportStage::Commit, .Message = "importAndRegister: 资产注册后不可访问(内部错误)" });
}

} // namespace pictor
