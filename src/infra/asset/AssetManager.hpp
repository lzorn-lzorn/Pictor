#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetManager.hpp — 资产 IO 层与运行时生命周期(infra/asset 模块)
// ============================================================================
//
// [分工]
//   Asset 不做 IO; AssetManager 按 Url.scheme() 分派 IAssetProvider
//   (File / Http / Embedded), 拿到字节后 Asset::finishLoad 注入。
//   AssetHandle = 运行时槽位句柄(带世代计数, 删除即失效); Url.hash =
//   运行时注册表键; GId = 持久身份索引。解码(第一次 as<T>())与字节注入
//   都在 AssetManager 侧串行化。
//
// [运行期资产 API(游戏内手工创建/删除/修改)]
//   create/fromNative        —— 原生对象经 codec 编码注册(不走导入管线)
//   createFromBytes          —— 裸负载注册(未知/自定义类别的通用路径)
//   registerOrGet/createOrReplace/duplicate —— 注册策略
//   mutate/rename/reload     —— 变更
//   unloadPayload/unloadDecoded/evict/destroy —— 卸载与删除(值语义下
//      删除 = 注册表级注销; 内存由 shared_ptr 自然释放)
//   save/loadUser            —— .asset 文件持久化(用户内容域, 不碰构建库)
//
// [删除语义]
//   evict    = 出注册表(句柄失效, 外部持有的 Asset 值因 shared_ptr 继续存活);
//   destroy  = evict + 依赖策略(FailIfReferenced 缺省 / Cascade 级联标记 /
//              Force 无视); 构建缓存与数据库条目的清除属 ImportService 域。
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
//   if (Asset const* Scene = Manager.asset(*Loaded)) {
//       auto const* SceneData = Scene->as<mirfak::scene::Scene>();
//   }

#include <infra/asset/Asset.hpp>
#include <infra/asset/AssetError.hpp>
#include <infra/asset/AssetHandle.hpp>
#include <infra/common/Url.hpp>
#include <infra/functions/GId.hpp>
#include <infra/functions/HandlePool.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace infra::asset {

/** @brief 字节源: 按 Url scheme 分派; 一个 Provider 对其权威的 scheme 负责。 */
class PICTOR_CORE_API IAssetProvider {
public:
    virtual ~IAssetProvider() = default;

    /** @brief 是否对该 Url 负责(权威失败即整体失败, 不再试探其他 Provider)。 */
    [[nodiscard]] virtual bool isAuthorityFor(infra::Url const& InUrl) const noexcept = 0;

    virtual std::expected<std::vector<std::byte>, std::string> load(infra::Url const& InUrl) = 0;

    /**
     * @brief 对该 Url 的类别提示(缺省 Unknown = 由 AssetManager 按扩展名推断)。
     * @note 包类 Provider(如 PakProvider)从封存信封恢复类别, 覆盖扩展名
     *       推断 —— 发布产物 Url 的扩展名不携带类别语义。
     */
    [[nodiscard]] virtual EAssetType typeHintFor(infra::Url const& InUrl) const noexcept
    {
        (void)InUrl;
        return EAssetType::Unknown;
    }
};

/** @brief 本地文件 Provider(file:// 与裸路径)。 */
class PICTOR_CORE_API FileProvider final : public IAssetProvider {
public:
    [[nodiscard]] bool isAuthorityFor(infra::Url const& InUrl) const noexcept override
    {
        return InUrl.isFile();
    }

    std::expected<std::vector<std::byte>, std::string> load(infra::Url const& InUrl) override;
};

/** @brief 彻底删除的依赖策略。 */
enum class EDeletePolicy : uint8_t {
    FailIfReferenced,   // 有依赖方则拒绝(错误信息带依赖计数)
    Cascade,            // 级联: 依赖方一并标记失败并出注册表
    Force,              // 无视依赖, 仅删除目标
};

/** @brief 同步资产管理器: 加载 + 运行时注册表(Url/GId 双索引) + 生命周期。 */
class PICTOR_CORE_API AssetManager {
public:
    AssetManager() = default;
    AssetManager(AssetManager const&) = delete;
    AssetManager& operator=(AssetManager const&) = delete;

    /** @brief 注册字节源 Provider(注册顺序即 isAuthorityFor 的询问顺序)。 */
    void registerProvider(std::unique_ptr<IAssetProvider> Provider);

    // ---- 加载 ----
    /**
     * @brief 同步加载: 构造壳(类型按扩展名推断) → Provider 取字节 →
     *        finishLoad → 入注册表。缓存命中(同 Url)返回同一句柄。
     */
    [[nodiscard]] std::expected<AssetHandle, AssetError> loadSync(infra::Url const& InUrl);

    /**
     * @brief 读用户内容 .asset 文件并注册(不动构建数据库 —— 用户内容与
     *        构建清单分域)。
     */
    [[nodiscard]] std::expected<AssetHandle, AssetError>
    loadUser(std::string_view FilePath);

    // ---- 查询(句柄化) ----
    [[nodiscard]] std::optional<AssetHandle> find(infra::Url const& InUrl) const noexcept;
    [[nodiscard]] std::optional<AssetHandle> find(GId const& Id) const noexcept;

    /** @brief 句柄 → 值(句柄失效返回 nullopt)。 */
    [[nodiscard]] std::optional<Asset> asset(AssetHandle Handle) const noexcept;

    /** @brief 句柄存活性(世代计数校验)。 */
    [[nodiscard]] bool isAlive(AssetHandle Handle) const noexcept
    {
        return Pool_.get(Handle) != nullptr;
    }

    [[nodiscard]] size_t count() const noexcept { return Pool_.size(); }

    /** @brief 枚举全部存活资产(遍历期间不得变更注册表; 回调收 Asset&)。 */
    template <typename Fn>
    void doForEachAlive(Fn&& Callback)
    {
        Pool_.doForEachAlive(std::forward<Fn>(Callback));
    }

    /** @brief 运行时依赖扫描: 引用该 Url 的全部存活句柄。 */
    [[nodiscard]] std::vector<AssetHandle> findDependents(infra::Url const& InUrl) const;

    // ---- 创建(游戏内手工创建; 不经导入管线) ----
    /**
     * @brief 原生对象 → codec 编码 → 注册(Url 冲突返回 AlreadyExists)。
     * @tparam T 原生对象类型(可拷贝; 类别须已注册 codec)
     */
    template <typename T>
    [[nodiscard]] std::expected<AssetHandle, AssetError>
    create(infra::Url InUrl, EAssetType InType, T const& Native)
    {
        if (find(InUrl)) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::AlreadyExists,
                "create: url already registered: " + std::string(InUrl.toString())));
        }
        std::expected<Asset, std::string> Built = Asset::fromNative(InUrl, InType, Native);
        if (!Built) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::CodecFailed, std::move(Built.error())));
        }
        return registerNew(std::move(*Built));
    }

    /** @brief 类型按 Url 扩展名推断的便捷重载。 */
    template <typename T>
    [[nodiscard]] std::expected<AssetHandle, AssetError> create(infra::Url InUrl, T const& Native)
    {
        return create(InUrl, Asset::inferTypeFromUrl(InUrl), Native);
    }

    /** @brief 裸负载注册(未知/自定义类别的通用路径)。 */
    [[nodiscard]] std::expected<AssetHandle, AssetError>
    createFromBytes(infra::Url InUrl, EAssetType InType, std::span<std::byte const> Bytes);

    /** @brief 注册或取既有(同 Url 先到先得, 返回既有身份)。 */
    AssetHandle registerOrGet(Asset InAsset);

    /** @brief 覆盖注册: 旧身份失效, 新资产入册。 */
    [[nodiscard]] std::expected<AssetHandle, AssetError>
    createOrReplace(infra::Url InUrl, Asset InAsset);

    /** @brief 克隆复制为新资产(新身份)。 */
    [[nodiscard]] std::expected<AssetHandle, AssetError>
    duplicate(AssetHandle Source, infra::Url NewUrl);

    // ---- 变更 ----
    /** @brief 改名(双索引重键; 新 Url 须未被占用)。 */
    [[nodiscard]] std::expected<void, AssetError> rename(AssetHandle Handle, infra::Url NewUrl);

    /** @brief 显式重载: 卸负载后重走 Provider(热重载手动触发)。 */
    [[nodiscard]] std::expected<void, AssetError> reload(AssetHandle Handle);

    /**
     * @brief 就地修改原生对象(解码 → Fn(T&) → 重编码 → 重算内容身份)。
     * @tparam T 原生对象类型(须与 codec 解码产物一致)
     */
    template <typename T, typename Fn>
    [[nodiscard]] std::expected<void, AssetError> mutate(AssetHandle Handle, Fn&& Mutator)
    {
        Asset* Target = Pool_.get(Handle);
        if (!Target) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::NotFound, "mutate: handle is dead"));
        }
        std::expected<void, std::string> Result = Target->template mutate<T>(std::forward<Fn>(Mutator));
        if (!Result) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::InvalidState, std::move(Result.error())));
        }
        return {};
    }

    // ---- 卸载与删除 ----
    /** @brief 卸负载(身份/Url/类型保留; 按需从 Provider 重载)。 */
    [[nodiscard]] std::expected<void, AssetError> unloadPayload(AssetHandle Handle);
    /** @brief 卸解码缓存(字节保留)。 */
    [[nodiscard]] std::expected<void, AssetError> unloadDecoded(AssetHandle Handle);
    /** @brief 出注册表(句柄失效; 外部 Asset 值按 shared_ptr 语义自然释放)。 */
    [[nodiscard]] std::expected<void, AssetError> evict(AssetHandle Handle);
    /**
     * @brief 彻底删除(evict + 依赖策略)。
     * @param Policy FailIfReferenced(缺省)/Cascade/Force, 见 EDeletePolicy
     */
    [[nodiscard]] std::expected<void, AssetError>
    destroy(infra::Url const& InUrl, EDeletePolicy Policy = EDeletePolicy::FailIfReferenced);

    // ---- 持久化(用户内容域) ----
    /** @brief 打包写 .asset 文件(原子写: 临时文件 + 重命名)。 */
    [[nodiscard]] std::expected<void, AssetError>
    save(AssetHandle Handle, std::string_view FilePath) const;

private:
    [[nodiscard]] AssetHandle registerNew(Asset InAsset);
    [[nodiscard]] std::expected<void, AssetError>
    removeSlot(AssetHandle Handle, bool RemoveIndexes);

    infra::HandlePool<AssetSlotTag, Asset> Pool_;
    std::unordered_map<uint64_t, AssetHandle> ByUrl_;   // Url.hash() 键
    std::unordered_map<GId, AssetHandle> ById_;         // 持久身份索引
    std::vector<std::unique_ptr<IAssetProvider>> Providers_;  // File/Http/Embedded
};

} // namespace infra::asset
