#pragma once

#include <infra/common/Export.hpp>
// ============================================================================
// ImportSettings.hpp — 导入设置: 版本化、不可变、可哈希的纯数据(infra/asset)
// ============================================================================
//
// [缓存键语义]
//   contentHash() 对全部字段做规范序列化后取 FNV-1a64。设置参与缓存键:
//   同一源文件在不同预设下产生不同哈希 → 不同产物(需求: 预设可组合)。
//   新增字段必须: ① Version 递增 ② 加入 contentHash 的规范序列化
//   ③ 缺省值保持旧行为(旧预设语义不变)。
//
// [v1 字段]
//   Platform        目标平台标签("" = 平台无关); 参与产物隔离
//   KeepSourceBytes 资产负载保留源字节(Image/Font/UiDesc 语义),
//                   否则负载为翻译后的中间表示(如 MeshData 二进制)

#include <cstdint>
#include <string>

namespace infra::asset {

struct PICTOR_CORE_API ImportSettings {
    uint32_t Version{1};        // 设置 schema 版本(参与哈希)
    std::string Platform;       // 目标平台标签; "" = 平台无关
    bool KeepSourceBytes{false};

    /** @brief 规范序列化哈希(确定性; 参与缓存键)。 */
    [[nodiscard]] uint64_t contentHash() const noexcept;

    [[nodiscard]] static ImportSettings defaults() noexcept { return {}; }
};

} // namespace infra::asset
