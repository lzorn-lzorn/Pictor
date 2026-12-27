#pragma once
// ============================================================================
// PkgBuilder.hpp — .pkg 运行时包构建器(infra/asset/pkg 模块)
// ============================================================================
//
// [定位]
//   构建期(或热更打包)把若干已打包为 PAS2 信封的资产编织成一个 .pkg 文件:
//   确定性排序 → 写入口区(16B 对齐) → 写索引(按 UrlHash 升序) → 末尾写
//   文件头(IndexOffset = 入口区末尾)。纯函数: 同输入必得逐字节相同输出
//   (无时间戳、无环境依赖)。
//
// [错误模型]
//   空输入 / 条目数超限 / 同 Url 哈希不同内容 / 非法 PAS2 信封 / 条目或
//   包体过大 → std::unexpected(诊断带 "pkg: " 前缀)。
//
// [线程契约] 纯函数, 任意线程可并发调用。

#include <infra/asset/pkg/PkgLayout.hpp>
#include <infra/common/Url.hpp>

#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace infra::pkg {

/** @brief 构建输入: (资产 Url, 已打包 PAS2 信封字节) 对; 信封由调用方 Asset::pack() 产出。 */
struct PICTOR_CORE_API PkgBuildInput {
    std::vector<std::pair<infra::Url, std::vector<std::byte>>> Entries;
};

/**
 * @brief 构建 .pkg 二进制(确定性; 文件布局见 PkgLayout.hpp)。
 * @param Input 条目(Url, PAS2 信封字节); 顺序无关, 内部按 Url.hash() 升序重排
 *        (同哈希按字节字典序, 稳定排序)
 * @param EntryCountMax 条目数上限(0 = 缺省 16M, 即 PkgDefaultMaxEntryCount);
 *        超限报错
 * @return 完整 .pkg 文件字节; 空输入 / 超限 / 同哈希不同内容 / 信封非法
 *         (过小或非 'PAS2' 魔数)/ 条目或包体超 4GB → 带上下文错误
 * @note ContentFastKey 取自 PAS2 信封头 +32 的 ContentId 字段前 8 字节
 *       (小端), 与 Asset::contentId().fastKey() 一致。
 */
[[nodiscard]] PICTOR_CORE_API std::expected<std::vector<std::byte>, std::string>
buildBundle(PkgBuildInput const& Input, uint32_t EntryCountMax = 0);

} // namespace infra::pkg
