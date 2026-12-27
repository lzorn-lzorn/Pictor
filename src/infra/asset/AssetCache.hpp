#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetCache.hpp — 内容寻址产物缓存(infra/asset 模块)
// ============================================================================
//
// [职责]
//   按缓存键(ImportService::CacheKey)存/取 PAS1 封装字节。条目不可变:
//   一旦写入永不改写, 失效只产生新条目, 清理由 pruneUnreferenced(以数据库
//   记录为存活集合)驱动。写入为原子(临时文件 + 重命名), 失败不产生半截条目。
//
// [线程契约] 单所有者(与 AssetManager 一致); 并发场景由调用方加锁。
//
// [目录布局] <Directory>/<16 位小写 hex>.asset(统一 .asset 后缀)

#include <infra/asset/ImportError.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace infra::asset {

class AssetDatabase;

/** @brief 清理统计(测试/诊断用)。 */
struct CachePruneStats {
    size_t RemovedEntries{0};    // 无数据库记录引用的 .asset 条目
    size_t RemovedTempFiles{0};  // 残留 .tmp 文件
};

class PICTOR_CORE_API AssetCache {
public:
    /** @brief 产物目录(缺省 "cache/assets"; 首次 store 前可改)。 */
    void setDirectory(std::string Directory) { DirectoryValue = std::move(Directory); }
    [[nodiscard]] std::string const& directory() const noexcept { return DirectoryValue; }

    /** @brief 读条目; 未命中返回 CacheIoFailed(调用方按缓存缺失降级重导)。 */
    [[nodiscard]] std::expected<std::vector<std::byte>, ImportError> load(uint64_t Key) const;

    /** @brief 原子写条目; 超 MaxEntryBytes 或 IO 失败返回 CacheIoFailed。 */
    std::expected<void, ImportError> store(uint64_t Key, std::span<std::byte const> Blob,
                                           size_t MaxEntryBytes);

    /**
     * @brief 清理: 数据库无记录的缓存条目 + 残留临时文件(原子写中断产物)。
     * @param Database 存活判定来源(其全部记录的 CacheKeyValue 为存活集合)。
     */
    [[nodiscard]] CachePruneStats pruneUnreferenced(AssetDatabase const& Database) const;

    /** @brief 键 → 文件名(小写 16 位 hex + ".asset")。 */
    [[nodiscard]] static std::string fileNameFor(uint64_t Key) noexcept;

private:
    std::string DirectoryValue{"cache/assets"};
};

} // namespace infra::asset
