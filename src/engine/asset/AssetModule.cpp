// AssetModule.cpp — 引擎侧资产模块实现(组装与集成注册).

#include <engine/asset/AssetModule.hpp>

#include <caelum/AssetBinding.hpp>
#include <infra/asset/AssetCodec.hpp>
#include <infra/asset/translators/ObjTranslator.hpp>
#include <infra/asset/translators/PasTranslator.hpp>
#include <infra/image/AssetBinding.hpp>
#include <infra/texture/AssetBinding.hpp>

#include <memory>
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
    // 显式注册(顺序即询问顺序): 引擎自导入(PAS1 魔数优先) → OBJ → 容器纹理
    // (KTX/DDS 魔数) → 图像 → UI。
    Translators.add(std::make_unique<infra::asset::PasTranslator>());
    Translators.add(std::make_unique<infra::asset::ObjTranslator>());
    infra::texture::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    infra::image::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
    caelum::ui::registerAssetIntegration(
        Translators, infra::asset::AssetCodecRegistry::instance());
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
    Cache.setDirectory(Root + "/cache/assets");
    Database.setPath(Root + "/assets.db.json");
}

std::expected<infra::asset::Asset, infra::asset::ImportError>
AssetModule::importAndRegister(std::string_view Path,
                               infra::asset::ImportSettings const& Settings)
{
    infra::asset::ImportRequest Request;
    Request.Source = infra::asset::Url::fromFile(Path);
    Request.Settings = Settings;
    auto Imported = Importer.importFile(Request);
    if (!Imported) {
        return std::unexpected(std::move(Imported.error()));
    }
    return Manager.registerAsset(std::move(Imported->AssetValue));
}

} // namespace pictor
