// ============================================================================
// PakProvider.cpp — .pkg 文件 IAssetProvider 实现
// ============================================================================

#include <infra/asset/pkg/PakProvider.hpp>

#include <infra/asset/Asset.hpp>

#include <utility>

namespace infra::pkg {

std::expected<void, std::string> PakProvider::open(std::string_view Path)
{
    auto Reader = PkgReader::openFile(Path);
    if (!Reader) {
        return std::unexpected(std::move(Reader.error()));
    }
    ReaderValue = std::make_unique<PkgReader>(std::move(*Reader));
    return {};
}

bool PakProvider::isAuthorityFor(infra::Url const& InUrl) const noexcept
{
    return ReaderValue != nullptr && ReaderValue->hasEntry(InUrl.hash());
}

std::expected<std::vector<std::byte>, std::string> PakProvider::load(infra::Url const& InUrl)
{
    if (!ReaderValue) {
        return std::unexpected("pkg: no package open");
    }
    auto Envelope = ReaderValue->findEntry(InUrl);
    if (!Envelope) {
        return std::unexpected(std::move(Envelope.error()));
    }
    // 包内条目 = PAS2 信封; AssetManager::loadSync 经 finishLoad 按裸负载注入
    // (不做信封解包), 故此处解包取负载字节 —— 信封头 ContentId 同时得到
    // 完整性校验; as<T>() 的 codec 才能对负载正常解码。
    auto Unpacked = infra::asset::Asset::unpack(*Envelope, InUrl);
    if (!Unpacked) {
        return std::unexpected("pkg: unpack failed: " + Unpacked.error());
    }
    std::span<std::byte const> const Payload = Unpacked->bytes();
    return std::vector<std::byte>(Payload.begin(), Payload.end());
}

infra::asset::EAssetType PakProvider::typeHintFor(infra::Url const& InUrl) const noexcept
{
    if (!ReaderValue) {
        return infra::asset::EAssetType::Unknown;
    }
    return ReaderValue->findEntryType(InUrl).value_or(infra::asset::EAssetType::Unknown);
}

std::expected<std::unique_ptr<PakProvider>, std::string>
openPakProvider(std::string_view Path)
{
    auto Provider = std::make_unique<PakProvider>();
    auto Opened = Provider->open(Path);
    if (!Opened) {
        return std::unexpected(std::move(Opened.error()));
    }
    return Provider;
}

} // namespace infra::pkg
