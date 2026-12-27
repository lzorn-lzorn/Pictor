#pragma once
// ============================================================================
// PakProvider.hpp — .pkg 文件 IAssetProvider(infra/asset/pkg 模块)
// ============================================================================
//
// [定位]
//   把 .pkg 包接入 AssetManager 的 Provider 分派: isAuthorityFor 以包内索引
//   的 Url 哈希命中与否裁决(读索引二分, const 安全); load 从包内取出 PAS2
//   信封并解包, 返回负载字节(AssetManager::loadSync 经 finishLoad 按裸负载
//   注入 —— 若直给信封字节, as<T>() 解码会失败; 实现细节见 PakProvider.cpp)。
//
// [使用]
//   AssetManager Manager;
//   if (auto Provider = infra::pkg::openPakProvider("content.pkg")) {
//       Manager.registerProvider(std::move(*Provider));
//   }
//   auto Loaded = Manager.loadSync(infra::Url::parse("content/main.scene"));
//
// [线程契约] open 之后只读; 与 AssetManager 同线程使用(AssetManager 单线程契约)。

#include <infra/asset/AssetManager.hpp>
#include <infra/asset/pkg/PkgReader.hpp>

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace infra::pkg {

/** @brief .pkg 文件 Provider: 权威性 = 包内索引命中; load = 取出信封并解包。 */
class PICTOR_CORE_API PakProvider final : public infra::asset::IAssetProvider {
public:
    /**
     * @brief 打开 .pkg 文件(整包读入内存并全量校验; 可重开: 覆盖旧包)。
     * @param Path .pkg 文件路径
     * @return 失败诊断(读取/校验错误)
     */
    std::expected<void, std::string> open(std::string_view Path);

    /**
     * @brief 权威性裁决: 包内索引含该 Url 哈希。
     * @param InUrl 资产定位符
     * @return 命中与否(未 open / 未命中 → false)
     */
    [[nodiscard]] bool isAuthorityFor(infra::Url const& InUrl) const noexcept override;

    /**
     * @brief 从包内加载: findEntry → Asset::unpack(PAS2) → 返回负载字节。
     * @param InUrl 资产定位符(须 isAuthorityFor 命中)
     * @return 负载字节(可直接被 AssetManager::finishLoad 注入并解码);
     *         未命中 / 信封解包失败带上下文诊断
     */
    std::expected<std::vector<std::byte>, std::string> load(infra::Url const& InUrl) override;

    /**
     * @brief 类别提示: 从封存信封头恢复资产类别(覆盖扩展名推断)。
     * @param InUrl 资产定位符
     * @return 信封内类别; 未命中 → Unknown(回落扩展名推断)
     */
    [[nodiscard]] infra::asset::EAssetType
    typeHintFor(infra::Url const& InUrl) const noexcept override;

private:
    std::unique_ptr<PkgReader> ReaderValue;
};

/**
 * @brief 便捷工厂: 打开 .pkg 并返回已就绪的 Provider。
 * @param Path .pkg 文件路径
 * @return 可直接 registerProvider 的 PakProvider; 失败带诊断
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::unique_ptr<PakProvider>, std::string>
openPakProvider(std::string_view Path);

} // namespace infra::pkg
