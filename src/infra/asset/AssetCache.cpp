// ============================================================================
// AssetCache.cpp — 内容寻址产物缓存实现
// ============================================================================

#include <infra/asset/AssetCache.hpp>

#include <filesystem>
#include <fstream>

namespace infra::asset {

namespace {

[[nodiscard]] ImportError ioError(std::string Message)
{
    return makeImportError(EImportErrorCode::CacheIoFailed, EImportStage::Commit,
                           std::move(Message));
}

[[nodiscard]] std::string toHex(uint64_t Value) noexcept
{
    static constexpr char Digits[] = "0123456789abcdef";
    std::string Out(16, '0');
    for (size_t Index = 0; Index < 16; ++Index) {
        Out[15 - Index] = Digits[(Value >> (Index * 4)) & 0xF];
    }
    return Out;
}

} // namespace

std::string AssetCache::fileNameFor(uint64_t Key) noexcept
{
    return toHex(Key) + ".pas";
}

std::expected<std::vector<std::byte>, ImportError> AssetCache::load(uint64_t Key) const
{
    std::filesystem::path const Path =
        std::filesystem::path(DirectoryValue) / fileNameFor(Key);
    std::ifstream Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream) {
        return std::unexpected(ioError("cache load: cannot open " + Path.string()));
    }
    std::streamsize const Size = Stream.tellg();
    if (Size < 0) {
        return std::unexpected(ioError("cache load: cannot size " + Path.string()));
    }
    Stream.seekg(0, std::ios::beg);
    std::vector<std::byte> Bytes(static_cast<size_t>(Size));
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return std::unexpected(ioError("cache load: read failed " + Path.string()));
    }
    return Bytes;
}

std::expected<void, ImportError> AssetCache::store(uint64_t Key,
                                                   std::span<std::byte const> Blob,
                                                   size_t MaxEntryBytes)
{
    if (Blob.size() > MaxEntryBytes) {
        return std::unexpected(ioError("cache store: entry exceeds MaxCacheEntryBytes"));
    }
    std::error_code ErrorCode;
    std::filesystem::path const Directory = std::filesystem::path(DirectoryValue);
    std::filesystem::create_directories(Directory, ErrorCode);
    if (ErrorCode) {
        return std::unexpected(ioError("cache store: cannot create directory: "
                                       + ErrorCode.message()));
    }

    std::filesystem::path const FinalPath = Directory / fileNameFor(Key);
    std::filesystem::path const TempPath =
        Directory / (fileNameFor(Key) + ".tmp");
    {
        std::ofstream Stream(TempPath, std::ios::binary | std::ios::trunc);
        if (!Stream) {
            return std::unexpected(ioError("cache store: cannot create temp file"));
        }
        if (!Blob.empty()) {
            Stream.write(reinterpret_cast<char const*>(Blob.data()),
                         static_cast<std::streamsize>(Blob.size()));
        }
        Stream.flush();
        if (!Stream) {
            return std::unexpected(ioError("cache store: write failed"));
        }
    }
    // 原子替换: 先删旧目标(Windows rename 不覆盖), 再重命名临时文件。
    std::filesystem::remove(FinalPath, ErrorCode);
    ErrorCode.clear();
    std::filesystem::rename(TempPath, FinalPath, ErrorCode);
    if (ErrorCode) {
        std::filesystem::remove(TempPath);
        return std::unexpected(ioError("cache store: rename failed: " + ErrorCode.message()));
    }
    return {};
}

} // namespace infra::asset
