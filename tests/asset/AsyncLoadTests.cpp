// ============================================================================
// AsyncLoadTests.cpp — 异步加载契约测试(句柄先发/完成泵/取消/合并/冲突)
// ============================================================================
//
// 覆盖: requestAsync 立即返回 Loading 句柄 → doPollAsync 完成 → Loaded /
// Future 与回调双通道送达 / 无 Provider 失败 / 取消 / 同 Url 合并 /
// 同步异步混用拒绝 / WorkerPool 真实异步路径(阻塞 Provider 控时序)。

#include "TestHarness.hpp"

#include <infra/asset/AssetManager.hpp>
#include <infra/asset/AssetCodec.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace infra::asset;

namespace {

[[nodiscard]] std::vector<std::byte> makeBytes(size_t Count, uint8_t Seed = 0)
{
    std::vector<std::byte> Bytes(Count);
    for (size_t Index = 0; Index < Count; ++Index) {
        Bytes[Index] = static_cast<std::byte>(static_cast<uint8_t>(Index + Seed));
    }
    return Bytes;
}

/** @brief 写临时文件(asset_tests_tmp 惯例; 返回路径)。 */
[[nodiscard]] std::string makeTempFile(std::string_view Name, std::vector<std::byte> const& Bytes)
{
    std::filesystem::path const Dir = "asset_tests_tmp";
    std::filesystem::create_directories(Dir);
    std::filesystem::path const Path = Dir / Name;
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    Stream.write(reinterpret_cast<char const*>(Bytes.data()),
                 static_cast<std::streamsize>(Bytes.size()));
    return Path.string();
}

/** @brief 可控阻塞 Provider: load 挂起至 Release(测取消/冲突时序)。 */
struct BlockingProvider final : IAssetProvider {
    [[nodiscard]] bool isAuthorityFor(infra::Url const& InUrl) const noexcept override
    {
        return InUrl.path().ends_with(".blocked");
    }

    std::expected<std::vector<std::byte>, std::string> load(infra::Url const&) override
    {
        std::unique_lock Lock(Mutex);
        Released.wait(Lock, [&] { return ReleasedFlag; });
        return makeBytes(8, 9);
    }

    void doRelease()
    {
        {
            std::scoped_lock Lock(Mutex);
            ReleasedFlag = true;
        }
        Released.notify_all();
    }

    ~BlockingProvider() override { doRelease(); }   // 防 worker 泄漏

    std::mutex Mutex;
    std::condition_variable Released;
    bool ReleasedFlag{false};
};

/** @brief 轮询泵直至在途数达标或超时(池化路径下 worker 完成有延迟)。 */
void drainUntilComplete(AssetManager& Manager, size_t ExpectedPending = 0,
                        int TimeoutMs = 5000)
{
    auto const Deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(TimeoutMs);
    while (Manager.pendingAsyncCount() != ExpectedPending
           && std::chrono::steady_clock::now() < Deadline) {
        Manager.doPollAsync();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Manager.doPollAsync();   // 末次泵(清空刚到达的完成)
}

} // namespace

TEST_CASE(AsyncRequestPollCompletes)
{
    std::string const Path = makeTempFile("async_basic.bin", makeBytes(32, 3));
    AssetManager Manager;
    Manager.registerProvider(std::make_unique<FileProvider>());

    infra::Url const Url = infra::Url::fromFile(Path);
    AssetHandle const Handle = Manager.requestAsync(Url);
    CHECK(Manager.isAlive(Handle));
    CHECK_EQ(Manager.asset(Handle)->state(), EAssetState::Loading);   // 句柄先发

    drainUntilComplete(Manager);
    CHECK_EQ(Manager.pendingAsyncCount(), 0u);
    std::optional<Asset> const Value = Manager.asset(Handle);
    REQUIRE(Value.has_value());
    CHECK_EQ(Value->state(), EAssetState::Loaded);
    CHECK_EQ(Value->bytes().size(), 32u);
    CHECK(Value->bytes()[0] == makeBytes(1, 3)[0]);
}

TEST_CASE(AsyncFutureAndCallbackDeliver)
{
    std::string const Path = makeTempFile("async_deliver.bin", makeBytes(16, 5));
    AssetManager Manager;
    Manager.registerProvider(std::make_unique<FileProvider>());
    infra::Url const Url = infra::Url::fromFile(Path);

    infra::Future<AssetHandle> FutureHandle = Manager.loadAsync(Url);
    std::optional<AssetHandle> CallbackHandle;
    bool CallbackError = false;
    Manager.loadAsync(Url, [&](std::expected<AssetHandle, AssetError> Result) {
        if (Result) {
            CallbackHandle = *Result;
        } else {
            CallbackError = true;
        }
    });

    drainUntilComplete(Manager);
    CHECK(FutureHandle.isReady());
    REQUIRE(CallbackHandle.has_value());
    CHECK(!CallbackError);
    CHECK_EQ(Manager.pendingAsyncCount(), 0u);
    auto const ByUrl = Manager.find(Url);
    REQUIRE(ByUrl.has_value());
    CHECK(*CallbackHandle == *ByUrl);   // 回调句柄 = 注册表句柄(同 Url 合并)
    CHECK_EQ(Manager.asset(*CallbackHandle)->state(), EAssetState::Loaded);
}

TEST_CASE(AsyncNoProviderFails)
{
    AssetManager Manager;
    infra::Url const Url = infra::Url::parse("nobody://nowhere/ghost.bin");

    bool GotError = false;
    EAssetErrorCode Code = EAssetErrorCode::None;
    Manager.loadAsync(Url, [&](std::expected<AssetHandle, AssetError> Result) {
        if (!Result) {
            GotError = true;
            Code = Result.error().Code;
        }
    });
    AssetHandle const Handle = Manager.requestAsync(Url);   // 合并同一请求
    (void)Handle;

    drainUntilComplete(Manager);
    CHECK(GotError);
    CHECK_EQ(Code, EAssetErrorCode::IoFailed);
    CHECK_EQ(Manager.asset(Handle)->state(), EAssetState::Failed);
    CHECK_EQ(Manager.pendingAsyncCount(), 0u);
}

TEST_CASE(AsyncCancelBeforeCompletion)
{
    // WorkerPool 真实异步: 阻塞 Provider 保证"取消发生在完成前"
    infra::WorkerPool::global().initialize(infra::WorkerPoolConfig{2});
    auto Provider = std::make_unique<BlockingProvider>();
    BlockingProvider* ProviderPtr = Provider.get();
    AssetManager Manager;
    Manager.registerProvider(std::move(Provider));

    infra::Url const Url = infra::Url::parse("content/hero.blocked");
    AssetHandle const Handle = Manager.requestAsync(Url);
    CHECK_EQ(Manager.asset(Handle)->state(), EAssetState::Loading);

    Manager.cancelAsync(Handle);
    ProviderPtr->doRelease();          // 放行 worker
    drainUntilComplete(Manager);       // 完成时按 Cancelled 收尾

    CHECK_EQ(Manager.asset(Handle)->state(), EAssetState::Failed);
    CHECK(Manager.asset(Handle)->error().find("cancelled") != std::string::npos);
    CHECK_EQ(Manager.pendingAsyncCount(), 0u);
}

TEST_CASE(AsyncDuplicateRequestsMerge)
{
    std::string const Path = makeTempFile("async_merge.bin", makeBytes(16, 7));
    AssetManager Manager;
    Manager.registerProvider(std::make_unique<FileProvider>());
    infra::Url const Url = infra::Url::fromFile(Path);

    AssetHandle const First = Manager.requestAsync(Url);
    AssetHandle const Second = Manager.requestAsync(Url);
    CHECK(First == Second);            // 同 Url 合并同一句柄

    size_t CallbackCount = 0;
    Manager.loadAsync(Url, [&](std::expected<AssetHandle, AssetError>) { ++CallbackCount; });
    Manager.loadAsync(Url, [&](std::expected<AssetHandle, AssetError>) { ++CallbackCount; });

    drainUntilComplete(Manager);
    CHECK_EQ(CallbackCount, 2u);       // 双回调都送达
    CHECK_EQ(Manager.asset(First)->state(), EAssetState::Loaded);
}

TEST_CASE(AsyncSyncConflictRejected)
{
    infra::WorkerPool::global().initialize(infra::WorkerPoolConfig{2});
    auto Provider = std::make_unique<BlockingProvider>();
    BlockingProvider* ProviderPtr = Provider.get();
    AssetManager Manager;
    Manager.registerProvider(std::move(Provider));

    infra::Url const Url = infra::Url::parse("content/hero2.blocked");
    AssetHandle const Handle = Manager.requestAsync(Url);

    auto const SyncAttempt = Manager.loadSync(Url);   // 在途时同步加载 → 拒绝
    REQUIRE(!SyncAttempt.has_value());
    CHECK_EQ(SyncAttempt.error().Code, EAssetErrorCode::InvalidState);

    ProviderPtr->doRelease();
    drainUntilComplete(Manager);
    CHECK_EQ(Manager.asset(Handle)->state(), EAssetState::Loaded);
}
