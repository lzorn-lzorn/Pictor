// ============================================================================
// AssetManager.cpp — 资产 IO 层与运行时生命周期实现
// ============================================================================

#include <infra/asset/AssetManager.hpp>

#include <atomic>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>

namespace infra::asset {

// ---- 异步加载内部结构(见 AssetManager.hpp [异步加载] 契约) ----

struct AssetManager::AsyncLoadRequest {
    AssetHandle Handle;
    IAssetProvider* Authority{nullptr};
    infra::Promise<AssetHandle> PromiseValue;
    std::vector<AsyncLoadCallback> Callbacks;
    bool Cancelled{false};
};

struct AssetManager::AsyncCompletion {
    uint64_t UrlHash{0};
    std::expected<std::vector<std::byte>, std::string> Bytes;
};

struct AssetManager::AsyncJobData {
    std::shared_ptr<AsyncLoadCore> Core;
    infra::Url Url;
    IAssetProvider* Provider{nullptr};
};

struct AssetManager::AsyncLoadCore {
    // 在途请求: 所有者线程读写(doPollAsync/cancelAsync/析构);
    std::unordered_map<uint64_t, std::unique_ptr<AsyncLoadRequest>> Pending;
    // 完成队列: worker 线程 push, 所有者线程在 doPollAsync 整批交换取出
    std::mutex QueueMutex;
    std::deque<AsyncCompletion> Completions;

    void doPost(AsyncCompletion Completion) {
        std::scoped_lock Lock(QueueMutex);
        Completions.push_back(std::move(Completion));
    }
};

// ============================ FileProvider ===================================

std::expected<std::vector<std::byte>, std::string> FileProvider::load(infra::Url const &InUrl) {
    std::string const Path(InUrl.path());
    std::ifstream     Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected("cannot open file: " + Path);
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected("cannot size file: " + Path);
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char *>(Bytes.data()), Size)) {
        return std::unexpected("read failed: " + Path);
    }
    return Bytes;
}

// ============================ AssetManager ===================================

void AssetManager::registerProvider(std::unique_ptr<IAssetProvider> Provider) {
    if (Provider) {
        Providers.push_back(std::move(Provider));
    }
}

std::expected<AssetHandle, AssetError> AssetManager::loadSync(infra::Url const &InUrl) {
    // 1. 缓存命中: 同 Url 返回同一句柄(异步在途 → 显式拒绝, 不混用两条路径)
    if (auto It = ByUrl.find(InUrl.hash()); It != ByUrl.end()) {
        if (Pool.isAlive(It->second)) {
            if (Pool.get(It->second)->state() == EAssetState::Loading) {
                return std::unexpected(AssetError{
                                           .Code    = EAssetErrorCode::InvalidState,
                                           .Message = "asset is loading asynchronously (use requestAsync/doPollAsync): " + std::string(InUrl.toString())
                                       });
            }
            return It->second;
        }
        ByUrl.erase(It); // 槽位失效(正常流程不可达, 防御性清理)
    }

    // 2. 找权威 Provider(可写指针: Provider 允许持有内部状态)
    IAssetProvider* Authority = nullptr;
    for (auto &Provider: Providers) {
        if (Provider->isAuthorityFor(InUrl)) {
            Authority = Provider.get();
            break;
        }
    }
    if (!Authority) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "no asset provider for url: " + std::string(InUrl.toString())
                               });
    }

    // 3. 取字节 -> 注入 -> 入注册表(类别: Provider 提示优先, 否则扩展名推断)
    auto Bytes = Authority->load(InUrl);
    if (!Bytes) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::IoFailed,
                                   .Message = std::move(Bytes.error())
                               });
    }
    Asset Shell = Asset::fromUrl(InUrl, Authority->typeHintFor(InUrl));
    if (auto Loaded = Shell.finishLoad(std::move(*Bytes)); !Loaded) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::InvalidState,
                                   .Message = std::move(Loaded.error())
                               });
    }
    return registerNew(std::move(Shell));
}

std::expected<AssetHandle, AssetError> AssetManager::loadUser(std::string_view FilePath) {
    std::string const Path(FilePath);
    std::ifstream     Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::IoFailed,
                                   .Message = "loadUser: cannot open file: " + Path
                               });
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::IoFailed,
                                   .Message = "loadUser: cannot size file: " + Path
                               });
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char *>(Bytes.data()), Size)) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::IoFailed,
                                   .Message = "loadUser: read failed: " + Path
                               });
    }
    std::expected<Asset, std::string> Unpacked = Asset::unpack(Bytes);
    if (!Unpacked) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::InvalidState,
                                   .Message = "loadUser: " + Unpacked.error()
                               });
    }
    return registerOrGet(std::move(*Unpacked));
}

std::optional<AssetHandle> AssetManager::find(infra::Url const &InUrl) const noexcept {
    auto const It = ByUrl.find(InUrl.hash());
    if (It == ByUrl.end() || !Pool.isAlive(It->second)) {
        return std::nullopt;
    }
    return It->second;
}

std::optional<AssetHandle> AssetManager::find(GId const &Id) const noexcept {
    auto const It = ById.find(Id);
    if (It == ById.end() || !Pool.isAlive(It->second)) {
        return std::nullopt;
    }
    return It->second;
}

std::optional<Asset> AssetManager::asset(AssetHandle Handle) const noexcept {
    if (Asset const* Value = Pool.get(Handle)) {
        return *Value;
    }
    return std::nullopt;
}

std::vector<AssetHandle> AssetManager::findDependents(infra::Url const &InUrl) const {
    std::vector<AssetHandle> Result;
    for (auto It = ByUrl.begin(); It != ByUrl.end(); ++It) {
        Asset const* Candidate = Pool.get(It->second);
        if (!Candidate) {
            continue;
        }
        for (AssetDependency const &Dep: Candidate->dependencies()) {
            if (Dep.UrlValue == InUrl) {
                Result.push_back(It->second);
                break;
            }
        }
    }
    return Result;
}

// ---- 注册 ----

AssetHandle AssetManager::registerNew(Asset InAsset) {
    AssetHandle const Handle = Pool.create(std::move(InAsset));
    Asset const*      Stored = Pool.get(Handle);
    ByUrl.emplace(Stored->url().hash(), Handle);
    ById.emplace(Stored->id(), Handle);
    return Handle;
}

AssetHandle AssetManager::registerOrGet(Asset InAsset) {
    // 身份稳定: 同 Url 已登记则返回既有句柄(调用方继续持有旧身份)。
    if (auto It = ByUrl.find(InAsset.url().hash()); It != ByUrl.end()) {
        if (Pool.isAlive(It->second)) {
            return It->second;
        }
        ByUrl.erase(It);
    }
    return registerNew(std::move(InAsset));
}

std::expected<AssetHandle, AssetError>
AssetManager::createFromBytes(infra::Url                 InUrl,
                              EAssetType                 InType,
                              std::span<std::byte const> Bytes) {
    if (find(InUrl)) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::AlreadyExists,
                                   .Message = "createFromBytes: url already registered: " + std::string(InUrl.toString())
                               });
    }
    return registerNew(Asset::fromBytes(std::move(InUrl), InType, Bytes));
}

std::expected<AssetHandle, AssetError>
AssetManager::createOrReplace(infra::Url InUrl, Asset InAsset) {
    if (auto It = ByUrl.find(InUrl.hash()); It != ByUrl.end()) {
        if (Pool.isAlive(It->second)) {
            if (auto Removed = removeSlot(It->second, true); !Removed) {
                return std::unexpected(std::move(Removed.error()));
            }
        }
        else {
            ByUrl.erase(It);
        }
    }
    InAsset.setUrl(std::move(InUrl));
    return registerNew(std::move(InAsset));
}

std::expected<AssetHandle, AssetError>
AssetManager::duplicate(AssetHandle Source, infra::Url NewUrl) {
    if (find(NewUrl)) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::AlreadyExists,
                                   .Message = "duplicate: url already registered: " + std::string(NewUrl.toString())
                               });
    }
    Asset const* Existing = Pool.get(Source);
    if (!Existing) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "duplicate: handle is dead"
                               });
    }
    return registerNew(Existing->clone(std::move(NewUrl)));
}

// ---- 变更 ----

std::expected<void, AssetError> AssetManager::rename(AssetHandle Handle, infra::Url NewUrl) {
    Asset* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "rename: handle is dead"
                               });
    }
    if (!NewUrl.isValid()) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::InvalidArgument,
                                   .Message = "rename: invalid url"
                               });
    }
    if (auto It = ByUrl.find(NewUrl.hash()); It != ByUrl.end()
                                             && Pool.isAlive(It->second) && It->second != Handle) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::AlreadyExists,
                                   .Message = "rename: url already registered: " + std::string(NewUrl.toString())
                               });
    }
    ByUrl.erase(Target->url().hash());
    Target->setUrl(std::move(NewUrl));
    ByUrl.emplace(Target->url().hash(), Handle);
    return {};
}

std::expected<void, AssetError> AssetManager::reload(AssetHandle Handle) {
    Asset* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "reload: handle is dead"
                               });
    }
    infra::Url const Url       = Target->url();
    IAssetProvider*  Authority = nullptr;
    for (auto &Provider: Providers) {
        if (Provider->isAuthorityFor(Url)) {
            Authority = Provider.get();
            break;
        }
    }
    if (!Authority) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "reload: no asset provider for url: " + std::string(Url.toString())
                               });
    }
    auto Bytes = Authority->load(Url);
    if (!Bytes) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::IoFailed,
                                   .Message = std::move(Bytes.error())
                               });
    }
    Target->unloadPayload();
    if (auto Loaded = Target->finishLoad(std::move(*Bytes)); !Loaded) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::InvalidState,
                                   .Message = std::move(Loaded.error())
                               });
    }
    return {};
}

// ---- 卸载与删除 ----

std::expected<void, AssetError> AssetManager::unloadPayload(AssetHandle Handle) {
    Asset* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "unloadPayload: handle is dead"
                               });
    }
    Target->unloadPayload();
    return {};
}

std::expected<void, AssetError> AssetManager::unloadDecoded(AssetHandle Handle) {
    Asset* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "unloadDecoded: handle is dead"
                               });
    }
    Target->unloadDecoded();
    return {};
}

std::expected<void, AssetError> AssetManager::evict(AssetHandle Handle) {
    return removeSlot(Handle, true);
}

std::expected<void, AssetError> AssetManager::removeSlot(AssetHandle Handle, bool RemoveIndexes) {
    Asset* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "removeSlot: handle is dead"
                               });
    }
    if (RemoveIndexes) {
        ByUrl.erase(Target->url().hash());
        ById.erase(Target->id());
    }
    Pool.destroy(Handle);
    return {};
}

std::expected<void, AssetError>
AssetManager::destroy(infra::Url const &InUrl, EDeletePolicy Policy) {
    auto It = ByUrl.find(InUrl.hash());
    if (It == ByUrl.end() || !Pool.isAlive(It->second)) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "destroy: asset not registered: " + std::string(InUrl.toString())
                               });
    }
    AssetHandle const              Target     = It->second;
    std::vector<AssetHandle> const Dependents = findDependents(InUrl);
    switch (Policy) {
        case EDeletePolicy::FailIfReferenced: {
            if (!Dependents.empty()) {
                return std::unexpected(AssetError{
                                           .Code    = EAssetErrorCode::StillReferenced,
                                           .Message = "destroy: asset referenced by " + std::to_string(Dependents.size()) + " dependent(s)"
                                       });
            }
            break;
        }
        case EDeletePolicy::Cascade: {
            for (AssetHandle const Dependent: Dependents) {
                if (Asset* Value = Pool.get(Dependent)) {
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
AssetManager::save(AssetHandle Handle, std::string_view FilePath) const {
    Asset const* Target = Pool.get(Handle);
    if (!Target) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::NotFound,
                                   .Message = "save: handle is dead"
                               });
    }
    std::expected<std::vector<std::byte>, std::string> Packed = Target->pack();
    if (!Packed) {
        return std::unexpected(AssetError{
                                   .Code    = EAssetErrorCode::InvalidState,
                                   .Message = std::move(Packed.error())
                               });
    }
    std::filesystem::path const Path(FilePath);
    std::error_code             Ec;
    if (std::filesystem::path const Parent = Path.parent_path(); !Parent.empty()) {
        std::filesystem::create_directories(Parent, Ec);
        if (Ec) {
            return std::unexpected(AssetError{
                                       .Code    = EAssetErrorCode::IoFailed,
                                       .Message = "save: cannot create directory " + Parent.string() + ": " + Ec.message()
                                   });
        }
    }
    // 原子写: 临时文件 + 重命名(失败不破坏旧文件)
    std::filesystem::path Tmp = Path;
    Tmp                       += ".tmp";
    {
        std::ofstream Stream(Tmp, std::ios::binary | std::ios::trunc);
        if (!Stream) {
            return std::unexpected(AssetError{
                                       .Code    = EAssetErrorCode::IoFailed,
                                       .Message = "save: cannot open " + Tmp.string()
                                   });
        }
        if (!Packed->empty()) {
            Stream.write(reinterpret_cast<char const *>(Packed->data()), static_cast<std::streamsize>(Packed->size()));
        }
        Stream.flush();
        if (!Stream) {
            std::filesystem::remove(Tmp, Ec);
            return std::unexpected(AssetError{
                                       .Code    = EAssetErrorCode::IoFailed,
                                       .Message = "save: write failed for " + Tmp.string()
                                   });
        }
    }
    std::filesystem::rename(Tmp, Path, Ec);
    if (Ec) {
        std::error_code EcRemove;
        std::filesystem::remove(Path, EcRemove);
        std::filesystem::rename(Tmp, Path, Ec);
        if (Ec) {
            return std::unexpected(AssetError{
                                       .Code    = EAssetErrorCode::IoFailed,
                                       .Message = "save: cannot replace " + Path.string() + ": " + Ec.message()
                                   });
        }
    }
    return {};
}

// ============================ 异步加载 =======================================

AssetManager::AssetManager() : Async(std::make_shared<AsyncLoadCore>()) {
}

AssetManager::~AssetManager() {
    // 在途请求以取消收尾(管理器销毁后不再有泵; worker 持 shared_ptr 保核心存活,
    // 迟到的完成入队后无人消费, 随核心释放)
    for (auto &[Hash, Request]: Async->Pending) {
        if (Asset *Target = Pool.get(Request->Handle); Target != nullptr) {
            Target->fail("asset manager destroyed during async load");
        }
        doCompleteAsync(*Request, std::unexpected(AssetError{
                                      .Code    = EAssetErrorCode::Cancelled,
                                      .Message = "asset manager destroyed during async load"
                                  }));
    }
    Async->Pending.clear();
}

void AssetManager::doCompleteAsync(AsyncLoadRequest &Request,
                                   std::expected<AssetHandle, AssetError> Result) {
    for (AsyncLoadCallback const &Callback: Request.Callbacks) {
        if (Callback) {
            Callback(Result);
        }
    }
    if (Result) {
        Request.PromiseValue.setValue(*Result);
    } else {
        Request.PromiseValue.setError(infra::makeScopeFailedError(Result.error().Message));
    }
}

AssetHandle AssetManager::requestAsync(infra::Url const &InUrl, infra::EPriority Priority) {
    // 1. 已有同 Url 资产: Loading → 返回既有句柄(合并); 其余状态 → 状态即答案
    if (auto It = ByUrl.find(InUrl.hash()); It != ByUrl.end() && Pool.isAlive(It->second)) {
        return It->second;
    }

    // 2. 权威 Provider(所有者线程解析; Provider 存活期须覆盖在途请求)
    IAssetProvider *Authority = nullptr;
    for (auto &Provider: Providers) {
        if (Provider->isAuthorityFor(InUrl)) {
            Authority = Provider.get();
            break;
        }
    }

    // 3. 壳注册(Loading 态; 尚无 GId, 只挂 ByUrl)
    Asset Shell = Asset::fromUrl(InUrl, Authority != nullptr ? Authority->typeHintFor(InUrl)
                                                             : EAssetType::Unknown);
    Shell.markLoading();
    AssetHandle const Handle = Pool.create(std::move(Shell));
    ByUrl.emplace(InUrl.hash(), Handle);
    auto Request = std::make_unique<AsyncLoadRequest>();
    Request->Handle    = Handle;
    Request->Authority = Authority;
    Async->Pending.emplace(InUrl.hash(), std::move(Request));

    if (Authority == nullptr) {
        // 4a. 无权威 Provider: 立即入队失败完成(经 doPollAsync 落 Failed)
        AsyncCompletion Completion;
        Completion.UrlHash = InUrl.hash();
        Completion.Bytes = std::unexpected("no asset provider for url: " + std::string(InUrl.toString()));
        Async->doPost(std::move(Completion));
        return Handle;
    }

    // 4b. 提交 IO 作业: WorkerPool 未初始化时降级为内联同步读(无池环境兜底)
    auto &GlobalPool = infra::WorkerPool::global();
    if (GlobalPool.isInitialized()) {
        auto *JobData = new AsyncJobData{Async, InUrl, Authority};
        // 非捕获 lambda 转函数指针; 成员上下文可访问私有嵌套类型
        GlobalPool.submit(infra::Job{JobData, [](void *Raw) noexcept {
            std::unique_ptr<AsyncJobData> Data(static_cast<AsyncJobData *>(Raw));
            AsyncCompletion            Completion;
            Completion.UrlHash = Data->Url.hash();
            Completion.Bytes   = Data->Provider->load(Data->Url);
            Data->Core->doPost(std::move(Completion));
        }}, Priority);
    } else {
        AsyncCompletion Completion;
        Completion.UrlHash = InUrl.hash();
        Completion.Bytes   = Authority->load(InUrl);
        Async->doPost(std::move(Completion));
    }
    return Handle;
}

infra::Future<AssetHandle>
AssetManager::loadAsync(infra::Url const &InUrl, infra::EPriority Priority) {
    // 已有资产: 按状态即时解析 / 复用在途 Promise / 立即失败
    if (auto It = ByUrl.find(InUrl.hash()); It != ByUrl.end() && Pool.isAlive(It->second)) {
        Asset *Existing = Pool.get(It->second);
        switch (Existing->state()) {
            case EAssetState::Loading: {
                if (auto P = Async->Pending.find(InUrl.hash()); P != Async->Pending.end()) {
                    return P->second->PromiseValue.getFuture();
                }
                break;
            }
            case EAssetState::Loaded:
            case EAssetState::Ready: {
                infra::Promise<AssetHandle> Ready;
                Ready.setValue(It->second);
                return Ready.getFuture();
            }
            case EAssetState::Failed: {
                infra::Promise<AssetHandle> Failed;
                Failed.setError(infra::makeScopeFailedError(Existing->error()));
                return Failed.getFuture();
            }
            case EAssetState::Empty:
                break;   // 无字节: 走正常请求路径
        }
    }
    requestAsync(InUrl, Priority);
    if (auto P = Async->Pending.find(InUrl.hash()); P != Async->Pending.end()) {
        return P->second->PromiseValue.getFuture();
    }
    infra::Promise<AssetHandle> Fallback;
    Fallback.setError(infra::makeScopeFailedError("loadAsync: internal error"));
    return Fallback.getFuture();
}

void AssetManager::loadAsync(infra::Url const &InUrl, AsyncLoadCallback Callback,
                             infra::EPriority Priority) {
    if (auto It = ByUrl.find(InUrl.hash()); It != ByUrl.end() && Pool.isAlive(It->second)) {
        Asset *Existing = Pool.get(It->second);
        switch (Existing->state()) {
            case EAssetState::Loading: {
                if (auto P = Async->Pending.find(InUrl.hash()); P != Async->Pending.end() && Callback) {
                    P->second->Callbacks.push_back(std::move(Callback));
                }
                return;
            }
            case EAssetState::Loaded:
            case EAssetState::Ready: {
                if (Callback) {
                    Callback(AssetHandle{It->second});
                }
                return;
            }
            case EAssetState::Failed: {
                if (Callback) {
                    Callback(std::unexpected(AssetError{
                                                  .Code    = EAssetErrorCode::InvalidState,
                                                  .Message = Existing->error()
                                              }));
                }
                return;
            }
            case EAssetState::Empty:
                break;
        }
    }
    AssetHandle const Handle = requestAsync(InUrl, Priority);
    if (auto P = Async->Pending.find(InUrl.hash()); P != Async->Pending.end() && Callback) {
        P->second->Callbacks.push_back(std::move(Callback));
    }
    (void)Handle;
}

void AssetManager::cancelAsync(AssetHandle Handle) {
    for (auto &[Hash, Request]: Async->Pending) {
        if (Request->Handle == Handle) {
            Request->Cancelled = true;
            return;
        }
    }
}

size_t AssetManager::doPollAsync() {
    std::deque<AsyncCompletion> Batch;
    {
        std::scoped_lock Lock(Async->QueueMutex);
        Batch.swap(Async->Completions);
    }
    size_t Processed = 0;
    for (AsyncCompletion &Completion: Batch) {
        auto It = Async->Pending.find(Completion.UrlHash);
        if (It == Async->Pending.end()) {
            continue;   // 请求已被取消/消费(防御)
        }
        AsyncLoadRequest &Request = *It->second;
        Asset *Target = Pool.get(Request.Handle);
        if (Target == nullptr) {
            Async->Pending.erase(It);
            continue;   // 资产被 evict: 丢弃结果
        }
        std::string const UrlText(Target->url().toString());
        if (Request.Cancelled) {
            Target->fail("async load cancelled: " + UrlText);
            doCompleteAsync(Request, std::unexpected(AssetError{
                                         .Code    = EAssetErrorCode::Cancelled,
                                         .Message = "async load cancelled: " + UrlText
                                     }));
        } else if (Completion.Bytes) {
            if (auto Finished = Target->finishLoad(std::move(*Completion.Bytes)); !Finished) {
                Target->fail(Finished.error());
                doCompleteAsync(Request, std::unexpected(AssetError{
                                             .Code    = EAssetErrorCode::InvalidState,
                                             .Message = std::move(Finished.error())
                                         }));
            } else {
                ById.emplace(Target->id(), Request.Handle);
                doCompleteAsync(Request, AssetHandle{Request.Handle});
            }
        } else {
            Target->fail(Completion.Bytes.error());
            doCompleteAsync(Request, std::unexpected(AssetError{
                                         .Code    = EAssetErrorCode::IoFailed,
                                         .Message = std::move(Completion.Bytes.error())
                                     }));
        }
        Async->Pending.erase(It);
        ++Processed;
    }
    return Processed;
}

size_t AssetManager::pendingAsyncCount() const noexcept {
    return Async != nullptr ? Async->Pending.size() : 0;
}

} // namespace infra::asset
