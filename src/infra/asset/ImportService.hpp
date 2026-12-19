#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// ImportService.hpp — 导入编排: 限额→哈希→探测→缓存→翻译→管线→落盘(infra/asset)
// ============================================================================
//
// [数据流]
//   importBytes:
//     ① 输入限额校验 + 源内容哈希(FNV-1a64)
//     ② TranslatorRegistry 探测(头字节嗅探, 按注册序)
//     ③ 增量命中: 数据库记录(源哈希/设置哈希/翻译器版本一致) → 缓存读 PAS1
//     ④ 未命中: 翻译 → 按类别选管线 → 步骤执行 → pack → 缓存写 → 数据库记
//   任何阶段的致命错误以 ImportError(阶段定位)返回; 可恢复告警进
//   ImportResult::Diagnostics。
//
// [缓存键]
//   CacheKey = H(源哈希 ‖ 翻译器 id ‖ 翻译器版本 ‖ 设置哈希 ‖ 管线哈希)
//   任一输入(源内容/导入器/设置/策略)变化 → 键变化 → 产物隔离。键为 64 位
//   进程内寻址值, 命中时以记录类型回查防御碰撞(见实现)。
//
// [依赖注入] 全部协作者(翻译器/缓存/数据库/管线/限额)经 ImportServiceConfig
//   显式注入; 本类不接触任何全局单例。

#include <infra/asset/AssetCache.hpp>
#include <infra/asset/AssetDatabase.hpp>
#include <infra/asset/ImportError.hpp>
#include <infra/asset/ImportSettings.hpp>
#include <infra/asset/ResourceLimits.hpp>
#include <infra/asset/Url.hpp>
#include <infra/asset/pipeline/Pipeline.hpp>
#include <infra/asset/translators/ITranslator.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace infra::asset {

/** @brief 产物缓存键(见类注释)。 */
struct PICTOR_CORE_API CacheKey {
    uint64_t Value{0};

    /** @brief 16 位小写 hex(文件名与诊断用)。 */
    [[nodiscard]] std::string hex() const;

    static CacheKey compute(uint64_t SourceHash, std::string_view TranslatorId,
                            uint32_t TranslatorVersion, uint64_t SettingsHash,
                            uint64_t PipelineHash);
};

/** @brief 一次导入的意图(调用方拥有; 服务不保留引用)。 */
struct ImportRequest {
    Url Source;
    ImportSettings Settings{};
    bool UseCache{true};
    bool SaveDatabase{true};
    std::stop_token Stop{};   // 协作取消(翻译器检查点)
};

/** @brief 导入结果: 成功 = Error.isOk() 且 AssetValue 有效。 */
struct ImportResult {
    Asset AssetValue;
    EImportStage CompletedStage{EImportStage::None};
    uint64_t CacheKeyValue{0};
    bool CacheHit{false};
    std::vector<std::string> Diagnostics;
    ImportError Error{};

    [[nodiscard]] bool isOk() const noexcept { return Error.isOk(); }
};

/** @brief 各资产类别的管线组合(v1 代码组装; 数据驱动预设为后续里程碑)。
 *  单所有者: 不可拷贝, 仅移动(步骤持 unique_ptr)。 */
struct PICTOR_CORE_API PipelineConfig {
    PipelineConfig() = default;
    PipelineConfig(PipelineConfig const&) = delete;
    PipelineConfig& operator=(PipelineConfig const&) = delete;
    PipelineConfig(PipelineConfig&&) = default;
    PipelineConfig& operator=(PipelineConfig&&) = default;

    [[nodiscard]] static PipelineConfig defaults();

    /** @brief 按类别查管线; 无步骤 = nullptr(直通)。 */
    [[nodiscard]] Pipeline const* findFor(EAssetType Type) const noexcept;

    std::vector<std::pair<EAssetType, Pipeline>> PerType;
};

/** @brief 服务依赖(显式注入; 指针可为空: 无缓存/无数据库/无管线均合法)。 */
struct ImportServiceConfig {
    TranslatorRegistry* Translators{nullptr};
    AssetCache* Cache{nullptr};
    AssetDatabase* Database{nullptr};
    PipelineConfig Pipelines{PipelineConfig::defaults()};
    ResourceLimits Limits{};
};

class PICTOR_CORE_API ImportService {
public:
    explicit ImportService(ImportServiceConfig Config);

    ImportService(ImportService const&) = delete;
    ImportService& operator=(ImportService const&) = delete;

    /** @brief 从内存字节导入(源 Url 仅作身份/路由, 字节为权威内容)。 */
    [[nodiscard]] std::expected<ImportResult, ImportError>
    importBytes(ImportRequest const& Request, std::span<std::byte const> Bytes);

    /** @brief 读文件后导入(文件不可读 → InvalidInput)。 */
    [[nodiscard]] std::expected<ImportResult, ImportError>
    importFile(ImportRequest const& Request);

    // ---- 观测(测试/诊断用; 单调递增) ----
    [[nodiscard]] uint64_t cacheHitCount() const noexcept { return CacheHits; }
    [[nodiscard]] uint64_t translateCount() const noexcept { return Translates; }

private:
    ImportServiceConfig ServiceConfig;
    uint64_t CacheHits{0};
    uint64_t Translates{0};
};

} // namespace infra::asset
