#pragma once
// ============================================================================
// PkgReader.hpp — .pkg 运行时包读取器(infra/asset/pkg 模块)
// ============================================================================
//
// [定位]
//   打开并持有 .pkg 文件字节, 在排序索引上二分查找 Url 哈希 / 线性查找内容
//   快键, 返回原始 PAS2 信封字节。打开时做全量校验(魔数/版本/标志/索引界/
//   升序/条目界内), 之后所有查询只读, 腐坏输入在打开期显式拒绝、不会越界。
//
// [错误模型]
//   打开与查询失败均带 "pkg: " 前缀的上下文诊断(如 "pkg: bad magic"、
//   "pkg: entry not found: <url>")。
//
// [线程契约] 打开后只读; 查询为纯读(hasEntry/entryCount 为 const noexcept,
//   可与读取方并发), 返回值为字节副本。
//
// [使用]
//   auto Reader = infra::pkg::PkgReader::openFile("content.pkg");
//   if (auto Bytes = Reader->findEntry(infra::Url::parse("content/main.scene"))) {
//       auto Asset = infra::asset::Asset::unpack(*Bytes, ...);
//   }

#include <infra/asset/AssetType.hpp>
#include <infra/asset/pkg/PkgLayout.hpp>
#include <infra/common/Url.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace infra::pkg {

/** @brief .pkg 读取器: 持有文件字节, 索引二分查找。 */
class PICTOR_CORE_API PkgReader {
public:
    /**
     * @brief 打开磁盘上的 .pkg 文件(读入全部字节并校验)。
     * @param Path 文件路径
     * @return 校验通过的读取器; 打开/读取/校验失败带上下文诊断
     */
    [[nodiscard]] static std::expected<PkgReader, std::string> openFile(std::string_view Path);

    /**
     * @brief 由内存字节构造(整体接管; 校验失败不持有)。
     * @param Bytes .pkg 文件字节(右值移交)
     * @return 校验通过的读取器; 校验失败带上下文诊断
     */
    [[nodiscard]] static std::expected<PkgReader, std::string>
    openMemory(std::vector<std::byte> Bytes);

    /**
     * @brief 按 Url 查找条目(Url.hash() 在排序索引上二分)。
     * @param InUrl 资产定位符
     * @return 原始 PAS2 信封字节副本; 未命中 → "pkg: entry not found: <url>"
     */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string>
    findEntry(infra::Url const& InUrl);

    /**
     * @brief 按内容快键查找条目(索引按 UrlHash 排序, 故线性扫描)。
     * @param ContentFastKey Asset::contentId().fastKey()
     *        (信封头 +32 ContentId 的前 8 字节小端)
     * @return 原始 PAS2 信封字节副本; 未命中 → 带快键十六进制值的错误
     */
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string>
    findEntryByFastKey(uint64_t ContentFastKey);

    /** @brief 包内条目数。 */
    [[nodiscard]] uint32_t entryCount() const noexcept { return EntryCount; }

    /** @brief 索引是否含该 Url 哈希(const 安全二分; PakProvider::isAuthorityFor 用)。 */
    [[nodiscard]] bool hasEntry(uint64_t UrlHash) const noexcept;

    /**
     * @brief 从封存信封头恢复资产类别(const 安全; 未命中返回 nullopt)。
     * @note 信封头 +8 为 u32 类别(见 Asset.hpp PAS2 布局); Provider 用它
     *       覆盖扩展名推断。
     */
    [[nodiscard]] std::optional<infra::asset::EAssetType>
    findEntryType(infra::Url const& InUrl) const noexcept;

private:
    /** @brief 接管字节: 构造 + 全量校验(校验失败经 expected 上报)。 */
    [[nodiscard]] static std::expected<PkgReader, std::string>
    validate(std::vector<std::byte> Bytes) noexcept;

    explicit PkgReader(std::vector<std::byte> Bytes) noexcept;

    /** @brief 读索引第 Index 条(界内由校验保证)。 */
    [[nodiscard]] PkgEntry readEntry(uint32_t Index) const noexcept;

    std::vector<std::byte> BytesValue;
    uint32_t EntryCount{0};
    uint64_t IndexOffset{0};
};

} // namespace infra::pkg
