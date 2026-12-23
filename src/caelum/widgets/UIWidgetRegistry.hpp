// UIWidgetRegistry.hpp — 控件类型注册表(B 方案 v2, 宏自由).
//
// 每类型一行注册: 类型名 + 工厂 + 自身字段表 + 插槽字段表(作为父时)。
// 注册集中在 impl/UIWidgetRegistry.cpp, 静态初始化期执行; 查找为线性
// 扫描(注册量个位数, 加载冷路径)。
//
// SlotTypeName: 该容器要求子控件 slot 显式携带的 type 名(规格: slot 必须
// 带 type, 与父容器不匹配 → 加载错误)。json 键为 kebab-case(如 "flex-grow"),
// 类型名/枚举值为 PascalCase(如 "CanvasPanel" / "StretchAll")。

#pragma once

#include <caelum/widgets/UIFieldTable.hpp>

#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace caelum::ui {

class UIWidgetRegistry {
public:
    struct TypeEntry {
        std::string_view Name;
        std::span<std::string_view const> Aliases;        // 旧类型名(命中告警)
        std::unique_ptr<Widget> (*Create)();
        std::span<FieldSpec const> Fields;      // 自身字段表
        std::string_view SlotTypeName;          // 作为父时要求子 slot 的 type 名
        std::span<FieldSpec const> SlotFields;  // 作为父时子插槽的字段表
    };

    static UIWidgetRegistry& instance() noexcept;

    UIWidgetRegistry(UIWidgetRegistry const&) = delete;
    UIWidgetRegistry& operator=(UIWidgetRegistry const&) = delete;

    void add(TypeEntry Entry);

    // 冷路径查找(线性: 类型数个位数); 未命中返回 nullptr.
    TypeEntry const* find(std::string_view Name) const noexcept;

    // 全表访问(别名解析/诊断用).
    TypeEntry const* at(size_t Index) const noexcept {
        return Index < Types.size() ? &Types[Index] : nullptr;
    }

    [[nodiscard]] size_t typeCount() const noexcept { return Types.size(); }

private:
    UIWidgetRegistry() = default;

    std::vector<TypeEntry> Types;
};

// 模板注册辅助(零宏; 默认工厂 make_unique<T>, 无默认构造的类型传自定义工厂).
template<class WidgetT>
void registerWidget(std::string_view Name, std::span<FieldSpec const> Fields,
                    std::span<FieldSpec const> SlotFields = {},
                    std::string_view SlotTypeName = {},
                    std::span<std::string_view const> Aliases = {}) {
    UIWidgetRegistry::instance().add(
        {Name, Aliases, []() -> std::unique_ptr<Widget> { return std::make_unique<WidgetT>(); },
         Fields, SlotTypeName, SlotFields});
}

} // namespace caelum::ui
