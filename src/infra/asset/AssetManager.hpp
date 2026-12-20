#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetManager.hpp — 资产 IO 层: 把 Url 变成字节, 驱动 Asset 状态机
// ============================================================================
//
// [分工]
//   Asset 不做 IO; AssetManager 按 Url.scheme() 分派 IAssetProvider
//   (File / Http / Embedded), 拿到字节后 Asset::finishLoad 注入。
//   Handle = 运行时槽位句柄; Url.hash = 运行时注册表键; GId = 持久身份索引。
//   解码(第一次 as<T>())与字节注入都在 AssetManager 侧串行化, 保证
//   "注入完成才对外可见, 解码只发生一次"(见 HandlePool 的单所有者契约)。
//
// [放置说明]
//   本类只依赖 infra(HandlePool / Url / Asset), 故落在 infra::asset 而非
//   engine —— 测试可 headless 链接, 任何模块(编辑器/离线烘焙/热更)都能用。
//
// [线程契约]
//   单所有者、无锁: 全部调用须同一线程(与 HandlePool 一致); 并发场景
//   由调用方加锁。异步加载(infra::task::Future)与热重载为后续里程碑。
//
// [使用]
//   AssetManager Manager;
//   Manager.registerProvider(std::make_unique<FileProvider>());
//   auto Loaded = Manager.loadSync(infra::url::Url::parse("content/main.scene"));
//   auto const* Scene = Loaded->as<mirfak::scene::Scene>();

#include <infra/asset/Asset.hpp>
#include <infra/functions/url/Url.hpp>
#include <infra/functions/GId.hpp>
#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace infra::asset {

/** @brief 字节源: 按 Url scheme 分派; 一个 Provider 对其权威的 scheme 负责。 */
class PICTOR_CORE_API IAssetProvider {
public:
    virtual ~IAssetProvider() = default;

    /** @brief 是否对该 Url 负责(权威失败即整体失败, 不再试探其他 Provider)。 */
    [[nodiscard]] virtual bool isAuthorityFor(infra::url::Url const& InUrl) const noexcept = 0;

    virtual std::expected<std::vector<std::byte>, std::string> load(infra::url::Url const& InUrl) = 0;
};

/** @brief 本地文件 Provider(file:// 与裸路径)。 */
class PICTOR_CORE_API FileProvider final : public IAssetProvider {
public:
    [[nodiscard]] bool isAuthorityFor(infra::url::Url const& InUrl) const noexcept override
    {
        return InUrl.isFile();
    }

    std::expected<std::vector<std::byte>, std::string> load(infra::url::Url const& InUrl) override;
};

/** @brief 同步资产管理器: 加载 + 运行时注册表(Url/GId 双索引)。 */
class PICTOR_CORE_API AssetManager {
public:
    AssetManager() = default;
    AssetManager(AssetManager const&) = delete;
    AssetManager& operator=(AssetManager const&) = delete;

    /** @brief 注册字节源 Provider(注册顺序即 isAuthorityFor 的询问顺序)。 */
    void registerProvider(std::unique_ptr<IAssetProvider> Provider);

    /**
     * @brief 同步加载: 构造壳(类型按扩展名推断) → Provider 取字节 →
     *        finishLoad → 入注册表。缓存命中(同 Url)返回同一身份的 Asset。
     */
    [[nodiscard]] std::expected<Asset, std::string> loadSync(infra::url::Url const& InUrl);

    /** @brief 按 Url 查已加载资产(未加载/已失效返回 nullptr)。 */
    [[nodiscard]] Asset const* findByUrl(infra::url::Url const& InUrl) const noexcept;

    /** @brief 按持久身份查已加载资产。 */
    [[nodiscard]] Asset const* findById(GId const& Id) const noexcept;

    /**
     * @brief 把已导入(或自构造)的资产登记进运行时注册表(Url/GId 双索引)。
     * @note 同 Url 已存在时返回既有身份(资产身份稳定: 先到先得), 不覆盖。
     */
    Asset registerAsset(Asset InAsset);

    [[nodiscard]] size_t size() const noexcept { return Pool_.size(); }

private:
    struct AssetTag {};
    using SlotHandle = infra::Handle<AssetTag>;

    infra::HandlePool<AssetTag, Asset> Pool_;                 // 槽位 + 世代
    std::unordered_map<uint64_t, SlotHandle> ByUrl_;          // Url.hash() 键
    std::unordered_map<GId, SlotHandle> ById_;                // 持久身份索引
    std::vector<std::unique_ptr<IAssetProvider>> Providers_;  // File/Http/Embedded
};

} // namespace infra::asset
