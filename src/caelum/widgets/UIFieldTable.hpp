// UIFieldTable.hpp — 字段特性表(B 方案 v2, 宏自由).
//
// 机制: 每个可序列化字段一行 FieldSpec{名字, 应用器}; 应用器经编译期
// 成员指针适配器 field() 生成(零宏/零 RTTI/零虚函数); 复合字段(多参/
// 自定义校验)手写 apply 函数再入表。加载是冷路径: 每字段一次函数指针
// 间接 + fromAdt 标量转换, 成功路径零分配; 运行时热路径零接触。

#pragma once

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/ComboBox.hpp>
#include <caelum/widgets/EditorView.hpp>
#include <caelum/widgets/Grid.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/widgets/ScaleBox.hpp>
#include <caelum/widgets/ScrollBox.hpp>
#include <caelum/widgets/TextInput.hpp>
#include <caelum/widgets/TextView.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <caelum/widgets/TreeView.hpp>
#include <caelum/widgets/Widget.hpp>

#include <infra/serde/SerdeADT.hpp>
#include <infra/serde/SerdeReflect.hpp>

#include <string>
#include <expected>
#include <string_view>
#include <type_traits>
#include <utility>

namespace caelum::ui {

// 字段应用器签名: 基址 + 中间结果 → 错误消息(空串 = 成功; 失败路径带字段名).
struct FieldSpec {
    std::string_view Name;
    std::string (*Apply)(void* Base, infra::SerdeADT const& Value);
};

// 成员 setter 类型萃取(解出字段类型).
template<class M> struct MemberSetterTraits;
template<class WidgetT, class FieldT>
struct MemberSetterTraits<void (WidgetT::*)(FieldT)> {
    using Widget = WidgetT;
    using Field = FieldT;
};
template<class WidgetT, class FieldT>
struct MemberSetterTraits<void (WidgetT::*)(FieldT) noexcept> {
    using Widget = WidgetT;
    using Field = FieldT;
};

// 单参数 setter 的编译期适配器: 成员指针作非类型模板参数(显式指定
// field<W, &W::setX>("x")), 捕获为空的 lambda 转函数指针 —— 零宏/零
// RTTI/零虚函数; constexpr 使字段表在静态初始化期整体常量求值.
template<class WidgetT, auto Setter>
constexpr FieldSpec field(std::string_view Name) {
    using M = decltype(Setter);
    static_assert(std::is_member_function_pointer_v<M>, "Setter 须为成员函数指针");
    using F = typename MemberSetterTraits<M>::Field;
    static_assert(std::is_same_v<typename MemberSetterTraits<M>::Widget, WidgetT>,
                  "Setter 所属类与模板实参不符");
    return {Name, [](void* Base, infra::SerdeADT const& Value) -> std::string {
        auto Converted = infra::fromAdt<F>(Value);
        if (!Converted) {
            return std::move(Converted.error());
        }
        (static_cast<WidgetT*>(Base)->*Setter)(std::move(*Converted));
        return {};
    }};
}

// 常量 setter 适配(按值传递, 如 EdgeInsets).
template<class WidgetT, auto Setter>
constexpr FieldSpec fieldValue(std::string_view Name) {
    using M = decltype(Setter);
    static_assert(std::is_member_function_pointer_v<M>, "Setter 须为成员函数指针");
    using F = typename MemberSetterTraits<M>::Field;
    static_assert(std::is_same_v<typename MemberSetterTraits<M>::Widget, WidgetT>,
                  "Setter 所属类与模板实参不符");
    return {Name, [](void* Base, infra::SerdeADT const& Value) -> std::string {
        auto Converted = infra::fromAdt<F>(Value);
        if (!Converted) {
            return std::move(Converted.error());
        }
        (static_cast<WidgetT*>(Base)->*Setter)(*Converted);
        return {};
    }};
}

} // namespace caelum::ui

// ---- UI 值类型 fromAdt 特化声明(全部声明于模板所属的 infra 命名空间;
// 定义见 impl/UILoader.cpp) ----
// Vec2f ← [x, y]; LinearColor4D ← [r, g, b, a]; Rect ← [x, y, w, h];
// EdgeInsets ← {l,t,r,b} | [l,t,r,b]; RenderTransform ← 对象; 枚举 ← 名字串.

namespace infra {
template<> std::expected<Vec2f, std::string> fromAdt<Vec2f>(SerdeADT const& Value);
template<> std::expected<LinearColor4D, std::string> fromAdt<LinearColor4D>(SerdeADT const& Value);
template<> std::expected<caelum::Rect, std::string> fromAdt<caelum::Rect>(SerdeADT const& Value);
template<> std::expected<caelum::EdgeInsets, std::string> fromAdt<caelum::EdgeInsets>(SerdeADT const& Value);
template<> std::expected<caelum::ui::RenderTransform, std::string> fromAdt<caelum::ui::RenderTransform>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EVisibility, std::string> fromAdt<caelum::ui::EVisibility>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EFlexDirection, std::string> fromAdt<caelum::ui::EFlexDirection>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EMainAxisAlignment, std::string> fromAdt<caelum::ui::EMainAxisAlignment>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ECrossAxisAlignment, std::string> fromAdt<caelum::ui::ECrossAxisAlignment>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EFlexOverflow, std::string> fromAdt<caelum::ui::EFlexOverflow>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EAlignment, std::string> fromAdt<caelum::ui::EAlignment>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EImageFitMode, std::string> fromAdt<caelum::ui::EImageFitMode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EImageLoading, std::string> fromAdt<caelum::ui::EImageLoading>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EIconPosition, std::string> fromAdt<caelum::ui::EIconPosition>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EButtonType, std::string> fromAdt<caelum::ui::EButtonType>(SerdeADT const& Value);
template<> std::expected<caelum::ui::NineSliceInsets, std::string> fromAdt<caelum::ui::NineSliceInsets>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EInputType, std::string> fromAdt<caelum::ui::EInputType>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ETextOverflow, std::string> fromAdt<caelum::ui::ETextOverflow>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EOrientation, std::string> fromAdt<caelum::ui::EOrientation>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EScrollMode, std::string> fromAdt<caelum::ui::EScrollMode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EScrollbarPosition, std::string> fromAdt<caelum::ui::EScrollbarPosition>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EScaleStretch, std::string> fromAdt<caelum::ui::EScaleStretch>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EStretchDirection, std::string> fromAdt<caelum::ui::EStretchDirection>(SerdeADT const& Value);
template<> std::expected<caelum::ui::GridTrack, std::string> fromAdt<caelum::ui::GridTrack>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ESelectionMode, std::string> fromAdt<caelum::ui::ESelectionMode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ComboOption, std::string> fromAdt<caelum::ui::ComboOption>(SerdeADT const& Value);
template<> std::expected<caelum::ui::TreeItemNode, std::string> fromAdt<caelum::ui::TreeItemNode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::LayoutPreset, std::string> fromAdt<caelum::ui::LayoutPreset>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ETextDirection, std::string> fromAdt<caelum::ui::ETextDirection>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EOverflowMode, std::string> fromAdt<caelum::ui::EOverflowMode>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ETextHAlign, std::string> fromAdt<caelum::ui::ETextHAlign>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ETextVAlign, std::string> fromAdt<caelum::ui::ETextVAlign>(SerdeADT const& Value);
template<> std::expected<caelum::ui::ELineEnding, std::string> fromAdt<caelum::ui::ELineEnding>(SerdeADT const& Value);
template<> std::expected<caelum::ui::EditorFoldedRange, std::string> fromAdt<caelum::ui::EditorFoldedRange>(SerdeADT const& Value);
} // namespace infra
