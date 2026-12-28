// ============================================================================
// AssetCache.cpp — 内容寻址产物缓存实现
// ============================================================================

#include <infra/asset/AssetCache.hpp>

#include <infra/asset/AssetDatabase.hpp>

#include <charconv>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace infra::asset {

namespace {

[[nodiscard]] ImportError ioError(std::string Message)
{
    return ImportError{ .Code = EImportErrorCode::CacheIoFailed, .Stage = EImportStage::Commit, .Message = std::move(Message) };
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

std::string AssetCache::getFileNameFor(uint64_t Key) noexcept
{
    return toHex(Key) + ".asset";
}

std::expected<std::vector<std::byte>, ImportError> AssetCache::load(uint64_t Key) const
{
    std::filesystem::path const Path =
        std::filesystem::path(DirectoryValue) / getFileNameFor(Key);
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

    std::filesystem::path const FinalPath = Directory / getFileNameFor(Key);
    std::filesystem::path const TempPath =
        Directory / (getFileNameFor(Key) + ".tmp");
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

CachePruneStats AssetCache::pruneUnreferenced(AssetDatabase const& Database) const
{
    CachePruneStats Stats;

    // 存活集合 = 数据库全部记录的缓存键
    std::unordered_set<uint64_t> AliveKeys;
    {
        // 数据库记录访问经公开查询面: 遍历全部(按 Id 索引不可枚举)——
        // v1 依赖 findAll 式的遍历, 由 AssetDatabase 提供轻量快照接口。
        std::vector<AssetRecord> const Snapshot = Database.snapshot();
        for (AssetRecord const& Record : Snapshot) {
            AliveKeys.insert(Record.CacheKeyValue);
        }
    }

    std::error_code ErrorCode;
    std::filesystem::path const Directory = std::filesystem::path(DirectoryValue);
    if (!std::filesystem::is_directory(Directory, ErrorCode)) {
        return Stats;   // 目录不存在 = 无条目可清
    }

    for (std::filesystem::directory_entry const& Entry :
         std::filesystem::directory_iterator(Directory, ErrorCode)) {
        if (ErrorCode) {
            break;
        }
        std::string const FileName = Entry.path().filename().string();
        if (FileName.size() == 16 + 6 && FileName.ends_with(".asset")) {
            // "16 位小写 hex.asset" → 键
            uint64_t Key = 0;
            auto const Result = std::from_chars(FileName.data(), FileName.data() + 16, Key, 16);
            if (Result.ec == std::errc{} && !AliveKeys.contains(Key)) {
                std::filesystem::remove(Entry.path(), ErrorCode);
                if (!ErrorCode) {
                    ++Stats.RemovedEntries;
                }
                ErrorCode.clear();
            }
        } else if (FileName.ends_with(".tmp")) {
            std::filesystem::remove(Entry.path(), ErrorCode);
            if (!ErrorCode) {
                ++Stats.RemovedTempFiles;
            }
            ErrorCode.clear();
        }
    }
    return Stats;
}

} // namespace infra::asset
