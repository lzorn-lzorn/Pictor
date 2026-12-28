#pragma once
// ============================================================================
// ContentId.hpp — 资产内容身份(BLAKE3-256, infra/asset 模块)
// ============================================================================
//
// [定位]
//   内容派生身份: 负载字节的 BLAKE3-256 摘要, 用于内容寻址去重(两张
//   内容相同的贴图共享同一产物)、依赖指纹与完整性校验。区别于 GId
//   (持久随机身份, 引用稳定)与 Url(定位符): ContentId 只回答"内容是什么"。
//
// [实现]
//   基于 external/BLAKE3/c 的官方 C 实现(公开领域, CC0/Apache-2.0 双许可)。
//   C API 不出公共头 —— 本头是唯一的 blake3 入口封装; 符号经 BLAKE3::blake3
//   静态库在最终链接时解析(Infra 伞形目标 PRIVATE 链接, 消费者无感)。
//
// [线程契约] 纯函数, 任意线程可并发调用。

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace infra::asset {

struct ContentId {
    std::array<uint8_t, 32> Bytes{};   // BLAKE3-256 原始摘要

    /** @brief 计算字节的 BLAKE3-256 摘要。 */
    [[nodiscard]] static ContentId compute(std::span<std::byte const> In) noexcept;

    /** @brief 全零摘要(未计算状态)。 */
    [[nodiscard]] static ContentId none() noexcept { return {}; }

    /** @brief 是否已计算(非全零)。 */
    [[nodiscard]] bool isValid() const noexcept;

    /** @brief 进程内快速键(前 8 字节小端; 碰撞由完整摘要兜底校验)。 */
    [[nodiscard]] uint64_t fastKey() const noexcept;

    /** @brief 64 位小写 hex(诊断/文件名用)。 */
    [[nodiscard]] std::string hex() const;

    auto operator<=>(ContentId const&) const = default;
};

} // namespace infra::asset
