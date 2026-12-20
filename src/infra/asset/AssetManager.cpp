// ============================================================================
// AssetManager.cpp — 资产 IO 层实现(同步加载 + FileProvider)
// ============================================================================

#include <infra/asset/AssetManager.hpp>

#include <fstream>
#include <string>
#include <utility>

namespace infra::asset {

// ============================ FileProvider ===================================

std::expected<std::vector<std::byte>, std::string> FileProvider::load(infra::url::Url const& InUrl)
{
    std::string const Path(InUrl.path());
    std::ifstream Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected("cannot open file: " + Path);
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected("cannot size file: " + Path);
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected("read failed: " + Path);
    }
    return Bytes;
}

// ============================ AssetManager ===================================

void AssetManager::registerProvider(std::unique_ptr<IAssetProvider> Provider)
{
    if (Provider) {
        Providers_.push_back(std::move(Provider));
    }
}

std::expected<Asset, std::string> AssetManager::loadSync(infra::url::Url const& InUrl)
{
    // ① 缓存命中: 同 Url 返回同一身份的 Asset(拷贝 O(1), 共享实现)
    if (auto It = ByUrl_.find(InUrl.hash()); It != ByUrl_.end()) {
        if (Asset const* Cached = Pool_.get(It->second)) {
            return *Cached;
        }
        ByUrl_.erase(It);   // 槽位失效(正常流程不可达, 防御性清理)
    }

    // ② 找权威 Provider(可写指针: Provider 允许持有内部状态)
    IAssetProvider* Authority = nullptr;
    for (auto& Provider : Providers_) {
        if (Provider->isAuthorityFor(InUrl)) {
            Authority = Provider.get();
            break;
        }
    }
    if (!Authority) {
        return std::unexpected(
            "no asset provider for url: " + std::string(InUrl.toString()));
    }

    // ③ 取字节 → 注入 → 入注册表
    auto Bytes = Authority->load(InUrl);
    if (!Bytes) {
        return std::unexpected(std::move(Bytes.error()));
    }
    Asset Shell = Asset::fromUrl(InUrl);   // 类型按扩展名推断
    if (auto Loaded = Shell.finishLoad(std::move(*Bytes)); !Loaded) {
        return std::unexpected(std::move(Loaded.error()));
    }
    SlotHandle const Slot = Pool_.create(Shell);
    ByUrl_.emplace(InUrl.hash(), Slot);
    ById_.emplace(Shell.id(), Slot);
    return Shell;
}

Asset const* AssetManager::findByUrl(infra::url::Url const& InUrl) const noexcept
{
    auto const It = ByUrl_.find(InUrl.hash());
    return It == ByUrl_.end() ? nullptr : Pool_.get(It->second);
}

Asset const* AssetManager::findById(GId const& Id) const noexcept
{
    auto const It = ById_.find(Id);
    return It == ById_.end() ? nullptr : Pool_.get(It->second);
}

Asset AssetManager::registerAsset(Asset InAsset)
{
    // 身份稳定: 同 Url 已登记则返回既有资产(调用方继续持有旧身份)。
    if (auto It = ByUrl_.find(InAsset.url().hash()); It != ByUrl_.end()) {
        if (Asset const* Existing = Pool_.get(It->second)) {
            return *Existing;
        }
        ByUrl_.erase(It);
    }
    SlotHandle const Slot = Pool_.create(InAsset);
    ByUrl_.emplace(InAsset.url().hash(), Slot);
    ById_.emplace(InAsset.id(), Slot);
    return InAsset;
}

} // namespace infra::asset
