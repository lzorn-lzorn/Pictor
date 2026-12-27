#pragma once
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
// [版本历史]
//   v1  Platform / KeepSourceBytes
//   v2  + ETextureImportMode(容器纹理的导入模式)

#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace infra::asset {

/** @brief 容器纹理导入模式(策略层决策; 参与缓存键)。 */
enum class ETextureImportMode : uint8_t {
    PassThrough = 0,   // 结构校验后负载透传(缺省; 无损, 运行时直读)
    TranscodeRgba8,    // KTX2 basis 超压缩 → 非超压缩 RGBA8 KTX2
                       // (KTX1/DDS/块压缩非 basis → Unsupported)
};

[[nodiscard]] constexpr std::string_view textureImportModeName(ETextureImportMode Mode) noexcept
{
    using namespace std::string_view_literals;
    switch (Mode) {
    case ETextureImportMode::PassThrough:    return "passThrough"sv;
    case ETextureImportMode::TranscodeRgba8: return "transcodeRgba8"sv;
    default:                                 return "unknown"sv;
    }
}

/**
 * @brief 一条分域类型化设置(键 + serde 值)。
 * @note 各模块(纹理/网格/数据表/骨骼…)经 TypedSettings.hpp 挂载自己的
 *       预设结构; 资产模块不感知具体类型 —— 与 codec/翻译器注册同哲学。
 */
struct TypedSettingEntry {
    std::string Key;
    SerdeADT Value;
};

struct PICTOR_CORE_API ImportSettings {
    uint32_t Version{3};       // 设置 schema 版本(参与哈希)
    std::string Platform;      // 目标平台标签; "" = 平台无关
    bool KeepSourceBytes{false};
    ETextureImportMode TextureMode{ETextureImportMode::PassThrough};
    std::vector<TypedSettingEntry> Extra;   // 分域类型化设置(声明序; 参与哈希)

    /** @brief 规范序列化哈希(确定性; 参与缓存键)。 */
    [[nodiscard]] uint64_t contentHash() const noexcept;

    [[nodiscard]] static ImportSettings defaults() noexcept { return {}; }
};

} // namespace infra::asset
