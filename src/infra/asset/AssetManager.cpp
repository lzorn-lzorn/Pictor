// ============================================================================
// AssetManager.cpp — 资产 IO 层与运行时生命周期实现
// ============================================================================

#include <infra/asset/AssetManager.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace infra::asset {

// ============================ FileProvider ===================================

std::expected<std::vector<std::byte>, std::string> FileProvider::load(infra::Url const& InUrl)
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

std::expected<AssetHandle, AssetError> AssetManager::loadSync(infra::Url const& InUrl)
{
    // ① 缓存命中: 同 Url 返回同一句柄
    if (auto It = ByUrl_.find(InUrl.hash()); It != ByUrl_.end()) {
        if (Pool_.isAlive(It->second)) {
            return It->second;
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
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound,
            "no asset provider for url: " + std::string(InUrl.toString())));
    }

    // ③ 取字节 → 注入 → 入注册表(类别: Provider 提示优先, 否则扩展名推断)
    auto Bytes = Authority->load(InUrl);
    if (!Bytes) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::IoFailed, std::move(Bytes.error())));
    }
    Asset Shell = Asset::fromUrl(InUrl, Authority->typeHintFor(InUrl));
    if (auto Loaded = Shell.finishLoad(std::move(*Bytes)); !Loaded) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::InvalidState, std::move(Loaded.error())));
    }
    return registerNew(std::move(Shell));
}

std::expected<AssetHandle, AssetError> AssetManager::loadUser(std::string_view FilePath)
{
    std::string const Path(FilePath);
    std::ifstream Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::IoFailed, "loadUser: cannot open file: " + Path));
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::IoFailed, "loadUser: cannot size file: " + Path));
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::IoFailed, "loadUser: read failed: " + Path));
    }
    std::expected<Asset, std::string> Unpacked = Asset::unpack(Bytes);
    if (!Unpacked) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::InvalidState, "loadUser: " + Unpacked.error()));
    }
    return registerOrGet(std::move(*Unpacked));
}

std::optional<AssetHandle> AssetManager::find(infra::Url const& InUrl) const noexcept
{
    auto const It = ByUrl_.find(InUrl.hash());
    if (It == ByUrl_.end() || !Pool_.isAlive(It->second)) {
        return std::nullopt;
    }
    return It->second;
}

std::optional<AssetHandle> AssetManager::find(GId const& Id) const noexcept
{
    auto const It = ById_.find(Id);
    if (It == ById_.end() || !Pool_.isAlive(It->second)) {
        return std::nullopt;
    }
    return It->second;
}

std::optional<Asset> AssetManager::asset(AssetHandle Handle) const noexcept
{
    if (Asset const* Value = Pool_.get(Handle)) {
        return *Value;
    }
    return std::nullopt;
}

std::vector<AssetHandle> AssetManager::findDependents(infra::Url const& InUrl) const
{
    std::vector<AssetHandle> Result;
    for (auto It = ByUrl_.begin(); It != ByUrl_.end(); ++It) {
        Asset const* Candidate = Pool_.get(It->second);
        if (!Candidate) {
            continue;
        }
        for (AssetDependency const& Dep : Candidate->dependencies()) {
            if (Dep.UrlValue == InUrl) {
                Result.push_back(It->second);
                break;
            }
        }
    }
    return Result;
}

// ---- 注册 ----

AssetHandle AssetManager::registerNew(Asset InAsset)
{
    AssetHandle const Handle = Pool_.create(std::move(InAsset));
    Asset const* Stored = Pool_.get(Handle);
    ByUrl_.emplace(Stored->url().hash(), Handle);
    ById_.emplace(Stored->id(), Handle);
    return Handle;
}

AssetHandle AssetManager::registerOrGet(Asset InAsset)
{
    // 身份稳定: 同 Url 已登记则返回既有句柄(调用方继续持有旧身份)。
    if (auto It = ByUrl_.find(InAsset.url().hash()); It != ByUrl_.end()) {
        if (Pool_.isAlive(It->second)) {
            return It->second;
        }
        ByUrl_.erase(It);
    }
    return registerNew(std::move(InAsset));
}

std::expected<AssetHandle, AssetError>
AssetManager::createFromBytes(infra::Url InUrl, EAssetType InType,
                              std::span<std::byte const> Bytes)
{
    if (find(InUrl)) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::AlreadyExists,
            "createFromBytes: url already registered: " + std::string(InUrl.toString())));
    }
    return registerNew(Asset::fromBytes(std::move(InUrl), InType, Bytes));
}

std::expected<AssetHandle, AssetError>
AssetManager::createOrReplace(infra::Url InUrl, Asset InAsset)
{
    if (auto It = ByUrl_.find(InUrl.hash()); It != ByUrl_.end()) {
        if (Pool_.isAlive(It->second)) {
            if (auto Removed = removeSlot(It->second, true); !Removed) {
                return std::unexpected(std::move(Removed.error()));
            }
        } else {
            ByUrl_.erase(It);
        }
    }
    InAsset.setUrl(std::move(InUrl));
    return registerNew(std::move(InAsset));
}

std::expected<AssetHandle, AssetError>
AssetManager::duplicate(AssetHandle Source, infra::Url NewUrl)
{
    if (find(NewUrl)) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::AlreadyExists,
            "duplicate: url already registered: " + std::string(NewUrl.toString())));
    }
    Asset const* Existing = Pool_.get(Source);
    if (!Existing) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "duplicate: handle is dead"));
    }
    return registerNew(Existing->clone(std::move(NewUrl)));
}

// ---- 变更 ----

std::expected<void, AssetError> AssetManager::rename(AssetHandle Handle, infra::Url NewUrl)
{
    Asset* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "rename: handle is dead"));
    }
    if (!NewUrl.isValid()) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::InvalidArgument, "rename: invalid url"));
    }
    if (auto It = ByUrl_.find(NewUrl.hash()); It != ByUrl_.end()
        && Pool_.isAlive(It->second) && It->second != Handle) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::AlreadyExists,
            "rename: url already registered: " + std::string(NewUrl.toString())));
    }
    ByUrl_.erase(Target->url().hash());
    Target->setUrl(std::move(NewUrl));
    ByUrl_.emplace(Target->url().hash(), Handle);
    return {};
}

std::expected<void, AssetError> AssetManager::reload(AssetHandle Handle)
{
    Asset* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "reload: handle is dead"));
    }
    infra::Url const Url = Target->url();
    IAssetProvider* Authority = nullptr;
    for (auto& Provider : Providers_) {
        if (Provider->isAuthorityFor(Url)) {
            Authority = Provider.get();
            break;
        }
    }
    if (!Authority) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound,
            "reload: no asset provider for url: " + std::string(Url.toString())));
    }
    auto Bytes = Authority->load(Url);
    if (!Bytes) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::IoFailed, std::move(Bytes.error())));
    }
    Target->unloadPayload();
    if (auto Loaded = Target->finishLoad(std::move(*Bytes)); !Loaded) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::InvalidState, std::move(Loaded.error())));
    }
    return {};
}

// ---- 卸载与删除 ----

std::expected<void, AssetError> AssetManager::unloadPayload(AssetHandle Handle)
{
    Asset* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "unloadPayload: handle is dead"));
    }
    Target->unloadPayload();
    return {};
}

std::expected<void, AssetError> AssetManager::unloadDecoded(AssetHandle Handle)
{
    Asset* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "unloadDecoded: handle is dead"));
    }
    Target->unloadDecoded();
    return {};
}

std::expected<void, AssetError> AssetManager::evict(AssetHandle Handle)
{
    return removeSlot(Handle, true);
}

std::expected<void, AssetError> AssetManager::removeSlot(AssetHandle Handle, bool RemoveIndexes)
{
    Asset* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "removeSlot: handle is dead"));
    }
    if (RemoveIndexes) {
        ByUrl_.erase(Target->url().hash());
        ById_.erase(Target->id());
    }
    Pool_.destroy(Handle);
    return {};
}

std::expected<void, AssetError>
AssetManager::destroy(infra::Url const& InUrl, EDeletePolicy Policy)
{
    auto It = ByUrl_.find(InUrl.hash());
    if (It == ByUrl_.end() || !Pool_.isAlive(It->second)) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound,
            "destroy: asset not registered: " + std::string(InUrl.toString())));
    }
    AssetHandle const Target = It->second;
    std::vector<AssetHandle> const Dependents = findDependents(InUrl);
    switch (Policy) {
    case EDeletePolicy::FailIfReferenced: {
        if (!Dependents.empty()) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::StillReferenced,
                "destroy: asset referenced by " + std::to_string(Dependents.size())
                    + " dependent(s)"));
        }
        break;
    }
    case EDeletePolicy::Cascade: {
        for (AssetHandle const Dependent : Dependents) {
            if (Asset* Value = Pool_.get(Dependent)) {
                Value->fail("dependency destroyed: " + std::string(InUrl.toString()));
            }
            [[maybe_unused]] auto Removed = removeSlot(Dependent, true);
        }
        break;
    }
    case EDeletePolicy::Force: {
        break;
    }
    }
    return removeSlot(Target, true);
}

// ---- 持久化 ----

std::expected<void, AssetError>
AssetManager::save(AssetHandle Handle, std::string_view FilePath) const
{
    Asset const* Target = Pool_.get(Handle);
    if (!Target) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::NotFound, "save: handle is dead"));
    }
    std::expected<std::vector<std::byte>, std::string> Packed = Target->pack();
    if (!Packed) {
        return std::unexpected(makeAssetError(
            EAssetErrorCode::InvalidState, std::move(Packed.error())));
    }
    std::filesystem::path const Path(FilePath);
    std::error_code Ec;
    if (std::filesystem::path const Parent = Path.parent_path(); !Parent.empty()) {
        std::filesystem::create_directories(Parent, Ec);
        if (Ec) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::IoFailed,
                "save: cannot create directory " + Parent.string() + ": " + Ec.message()));
        }
    }
    // 原子写: 临时文件 + 重命名(失败不破坏旧文件)
    std::filesystem::path Tmp = Path;
    Tmp += ".tmp";
    {
        std::ofstream Stream(Tmp, std::ios::binary | std::ios::trunc);
        if (!Stream) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::IoFailed, "save: cannot open " + Tmp.string()));
        }
        if (!Packed->empty()) {
            Stream.write(reinterpret_cast<char const*>(Packed->data()),
                         static_cast<std::streamsize>(Packed->size()));
        }
        Stream.flush();
        if (!Stream) {
            std::filesystem::remove(Tmp, Ec);
            return std::unexpected(makeAssetError(
                EAssetErrorCode::IoFailed, "save: write failed for " + Tmp.string()));
        }
    }
    std::filesystem::rename(Tmp, Path, Ec);
    if (Ec) {
        std::error_code EcRemove;
        std::filesystem::remove(Path, EcRemove);
        std::filesystem::rename(Tmp, Path, Ec);
        if (Ec) {
            return std::unexpected(makeAssetError(
                EAssetErrorCode::IoFailed,
                "save: cannot replace " + Path.string() + ": " + Ec.message()));
        }
    }
    return {};
}

} // namespace infra::asset
