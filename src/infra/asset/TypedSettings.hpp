#pragma once
// ============================================================================
// TypedSettings.hpp — 分域类型化导入设置的通用载体(infra/asset 模块)
// ============================================================================
//
// [定位]
//   各烹饪模块(纹理/网格/数据表/骨骼…)的预设结构以 "键 + SerdeADT 值"
//   挂载进 ImportSettings::Extra; 资产模块不感知任何具体类型(与 codec/
//   翻译器注册同一哲学)。全部条目按 Key 规范排序后进入
//   ImportSettings::contentHash —— 任一预设内容变化即换缓存键, 增量
//   机制零改动。
//
// [使用]
//   ImportSettings Settings;
//   infra::asset::setTypedSetting(Settings, "mesh", MeshCookSettings{...});
//   auto Mesh = infra::asset::getTypedSetting<MeshCookSettings>(Settings, "mesh");
//
// [线程契约] 纯值操作, 任意线程可用。

#include <infra/asset/ImportSettings.hpp>
#include <infra/serde/SerdeReflect.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace infra::asset {

/**
 * @brief 挂载/覆盖一条类型化设置(键重复时覆盖, 其余声明序保持)。
 * @param Settings 目标设置
 * @param Key 分域键(约定如 "mesh" / "texture" / "datatable")
 * @param Value 预设值的格式无关表示(SerdeADT)
 */
inline void setTypedSetting(ImportSettings& Settings, std::string Key, SerdeADT Value)
{
    for (TypedSettingEntry& Entry : Settings.Extra) {
        if (Entry.Key == Key) {
            Entry.Value = std::move(Value);
            return;
        }
    }
    Settings.Extra.push_back({std::move(Key), std::move(Value)});
}

/**
 * @brief 查询类型化设置条目(未设置返回 nullptr; 返回指针随 Settings 存亡)。
 */
[[nodiscard]] inline SerdeADT const* findTypedSetting(ImportSettings const& Settings,
                                                     std::string_view Key) noexcept
{
    for (TypedSettingEntry const& Entry : Settings.Extra) {
        if (Entry.Key == Key) {
            return &Entry.Value;
        }
    }
    return nullptr;
}

/**
 * @brief 便捷挂载: 结构体经反射 → SerdeADT → Extra。
 * @tparam T 预设结构类型(已 REFL_TYPE 注册或 serde 可转换)
 */
template <typename T>
inline void setTypedSetting(ImportSettings& Settings, std::string Key, T const& Value)
{
    setTypedSetting(Settings, std::move(Key), toAdt(Value));
}

/**
 * @brief 便捷读取: Extra → SerdeADT → 结构体。
 * @tparam T 预设结构类型
 * @return 键缺失或反序列化失败时返回诊断
 */
template <typename T>
[[nodiscard]] inline std::expected<T, std::string>
getTypedSetting(ImportSettings const& Settings, std::string_view Key)
{
    SerdeADT const* Value = findTypedSetting(Settings, Key);
    if (!Value) {
        return std::unexpected("typed setting '" + std::string(Key) + "' not present");
    }
    return fromAdt<T>(*Value);
}

} // namespace infra::asset
