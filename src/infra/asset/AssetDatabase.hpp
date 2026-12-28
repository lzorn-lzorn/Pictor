#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// AssetDatabase.hpp — 资产注册表: 身份/来源/缓存键/依赖/出处(infra/asset)
// ============================================================================
//
// [职责]
//   AssetRecord 是"导入提交"的持久记录: 稳定身份(GId)与文件路径解耦, 来源
//   哈希 + 设置哈希 + 翻译器版本共同决定缓存键; 依赖表支撑失效查询。持久化
//   为 JSON(SerdeJsonEngine), 原子写(临时文件 + 重命名)。
//
// [查询复杂度] v1 线性扫描(资产量级 < 万); 接口按"查询"而非"存储"设计,
//   规模增长后内部换邻接表, 调用方零改动。
//
// [线程契约] 单所有者(与 AssetManager 一致); 并发场景由调用方加锁。

#include <infra/asset/AssetType.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/functions/GId.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

struct AssetRecord {
    infra::GId Id;                              // 资产持久身份(Asset::id())
    std::string Source;                         // canonical url 文本(定位符, 非身份)
    uint64_t SourceHash{0};                     // 源字节 FNV-1a64
    uint64_t CacheKeyValue{0};                  // 产物缓存键(见 ImportService::CacheKey)
    EAssetType Type{EAssetType::Unknown};
    std::string TranslatorId;                   // 出处: 翻译器身份与版本
    uint32_t TranslatorVersion{0};
    uint64_t SettingsHash{0};                   // 出处: 导入设置哈希
    std::vector<std::string> Dependencies;      // 依赖的 canonical url 文本
    uint64_t ImportedUnixSeconds{0};            // 元数据(不入缓存键)
};

/**
 * @brief 资产注册表(JSON 持久化; 空路径 = 仅内存)。
 */
class PICTOR_CORE_API AssetDatabase {
public:
    /** @brief 数据库文件路径(缺省 "intermediate/assets.db.json"; 首次 load/save 前可改)。 */
    void setPath(std::string Path) { PathValue = std::move(Path); }
    [[nodiscard]] std::string const& path() const noexcept { return PathValue; }

    /** @brief 从 PathValue 载入; 空路径或文件不存在 = 空库(不视为错误)。 */
    std::expected<void, ImportError> load();

    /** @brief 保存到 PathValue(原子写); 空路径 = 内存态不落盘。 */
    [[nodiscard]] std::expected<void, ImportError> save() const;

    /** @brief 插入/覆盖记录(同 Id 或同 (来源, 缓存键) 命中即覆盖)。 */
    void put(AssetRecord Record);

    [[nodiscard]] AssetRecord const* findById(GId const& Id) const noexcept;
    [[nodiscard]] AssetRecord const* findBySource(std::string_view Canonical) const noexcept;

    /** @brief 全部记录的副本(v1 线性; 供缓存清理/诊断遍历)。 */
    [[nodiscard]] std::vector<AssetRecord> snapshot() const { return Records; }

    /** @brief 以导入期消费边依赖该来源的全部记录(v1 线性扫描)。 */
    [[nodiscard]] std::vector<AssetRecord const*>
    findDependents(std::string_view Canonical) const;

    [[nodiscard]] size_t size() const noexcept { return Records.size(); }
    void clear() noexcept { Records.clear(); }

private:
    std::string PathValue{"intermediate/assets.db.json"};
    std::vector<AssetRecord> Records;
};

} // namespace infra::asset
