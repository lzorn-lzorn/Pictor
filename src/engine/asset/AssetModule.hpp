// AssetModule.hpp — 引擎侧资产模块: 组装 infra/asset 全部服务并注册集成.
//
// [组装职责]
//   * 持有翻译器注册表 / 产物缓存 / 资产数据库 / 运行时资产管理器 /
//     导入编排服务的实例(单所有者);
//   * 首次访问(self())时把全部资产集成显式注册进来: 内置翻译器
//     (PasTranslator 引擎自导入 / ObjTranslator)、infra::texture 的纹理集成、
//     caelum 的 UI 描述集成; 内置 Mesh/Scene/Font codec 由
//     AssetCodecRegistry::instance() 自注册;
//   * 依赖注入的边界止于本模块: 引擎其他部分只经 self() 使用现成服务;
//     测试/工具进程可用同一套公开 API 自行组装(无全局耦合)。
//
// [路径约定] 缓存目录 "intermediate/cache/assets", 数据库文件
//   "intermediate/assets.db.json"(相对项目根; 中间产物归 intermediate/)。

#pragma once

#include <infra/asset/AssetCache.hpp>
#include <infra/asset/AssetDatabase.hpp>
#include <infra/asset/AssetManager.hpp>
#include <infra/asset/ImportService.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <expected>
#include <string_view>

namespace pictor {

class PICTOR_CORE_API AssetModule {
public:
    [[nodiscard]] static AssetModule& self() noexcept;

    [[nodiscard]] infra::asset::AssetManager& manager() noexcept { return Manager; }
    [[nodiscard]] infra::asset::ImportService& importer() noexcept { return Importer; }
    [[nodiscard]] infra::asset::AssetDatabase& database() noexcept { return Database; }
    [[nodiscard]] infra::asset::AssetCache& cache() noexcept { return Cache; }
    [[nodiscard]] infra::asset::TranslatorRegistry& translators() noexcept { return Translators; }

    /** @brief 缓存/数据库根目录(须在首次导入前设置)。 */
    void setRootDirectory(std::string_view Directory);

    /**
     * @brief 便捷: 读文件 → 导入 → 登记进运行时管理器(Url/GId 双索引)。
     * @param Path 源文件路径(裸路径按本地文件解析)
     * @return 成功 = 已登记资产(同 Url 重复导入返回既有身份)
     */
    [[nodiscard]] std::expected<infra::asset::Asset, infra::asset::ImportError>
    importAndRegister(std::string_view Path,
                      infra::asset::ImportSettings const& Settings = {});

    AssetModule(AssetModule const&) = delete;
    AssetModule& operator=(AssetModule const&) = delete;

private:
    AssetModule();   // 惰性: self() 首次访问时注册全部集成
    ~AssetModule();

    infra::asset::TranslatorRegistry Translators;
    infra::asset::AssetCache Cache;
    infra::asset::AssetDatabase Database;
    infra::asset::AssetManager Manager;
    infra::asset::ImportService Importer;
};

} // namespace pictor
