// UIWindowLoader.hpp — 窗口文件加载器(补充方案 §4/§6).
//
// 窗口文件 = { "version": 1, "schema": {...窗口描述}, "root": {...控件树} }。
// schema 经字段表(UIWindowSchemaFields)按名字串应用到 UIWindowSchema;
// root 复用 UILoader 建树。错误带字段路径, 单字段失败降级为告警(与
// UILoader 语义一致)。
//
// 反射约定: 本头声明的 fromAdt 特化即"名字串 → 枚举"的映射表
// (PascalCase 枚举值), json 必须与这些表一致。

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/UILoader.hpp>
#include <caelum/UIShortcut.hpp>
#include <caelum/UIWindow.hpp>

#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

struct UIWindowLoadResult
{
    UIWindowSchema Schema;
    std::unique_ptr<Widget> Root;
    std::vector<std::string> Warnings;
};

class PICTOR_CORE_API UIWindowLoader
{
public:
    UIWindowLoader() = delete;

    // 中间结果(SerdeADT) → {schema, 控件树}; 失败返回带路径的错误消息.
    static std::expected<UIWindowLoadResult, std::string> load(
        infra::SerdeADT const& Adt, UILoadOptions const& Options = {});

    // 文件 → 文本 → 中间结果 → 窗口描述 + 控件树.
    static std::expected<UIWindowLoadResult, std::string> loadFile(
        std::string_view Path, UILoadOptions const& Options = {});
};

} // namespace caelum::ui

// ---- 窗口域枚举 fromAdt 特化声明(定义见 impl/UIWindowLoader.cpp) ----
namespace infra {
template<> std::expected<caelum::ui::EWindowType, std::string> fromAdt<caelum::ui::EWindowType>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EWindowLifetime, std::string> fromAdt<caelum::ui::EWindowLifetime>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EOpenMode, std::string> fromAdt<caelum::ui::EOpenMode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EWindowAnimation, std::string> fromAdt<caelum::ui::EWindowAnimation>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EFocusPolicy, std::string> fromAdt<caelum::ui::EFocusPolicy>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EActivationPolicy, std::string> fromAdt<caelum::ui::EActivationPolicy>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EChildrenLayout, std::string> fromAdt<caelum::ui::EChildrenLayout>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EAudioPolicy, std::string> fromAdt<caelum::ui::EAudioPolicy>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EMediaKeysScope, std::string> fromAdt<caelum::ui::EMediaKeysScope>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EWindowRelationship, std::string> fromAdt<caelum::ui::EWindowRelationship>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EShortcutScope, std::string> fromAdt<caelum::ui::EShortcutScope>(SerdeADT const& Value);
} // namespace infra
