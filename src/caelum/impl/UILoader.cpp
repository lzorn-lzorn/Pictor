// UILoader.cpp — 表驱动加载执行链(B 方案 v2) + UI 值类型 fromAdt 特化.
//
// 加载为冷路径: 每字段一次函数指针间接 + fromAdt 标量转换, 成功路径零分配;
// 错误/告警路径才构造字符串。运行时热路径零接触。
//
// json 命名契约: 字段键 kebab-case("flex-grow"), 类型名/枚举值 PascalCase
// ("CanvasPanel"/"StretchAll"); 旧 camelCase 枚举名保留兼容(告警)。

#include <caelum/UILoader.hpp>

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/widgets/EditorView.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/StringId.hpp>
#include <caelum/widgets/TextView.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <caelum/widgets/UIWidgetRegistry.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <array>
#include <fstream>
#include <optional>
#include <sstream>

namespace caelum::ui {
namespace {

// 名字 → 枚举 通用查找(冷路径); 支持旧名别名(命中告警由调用方决定).
template<class Enum>
std::expected<Enum, std::string> enumFromName(
    std::string_view Name, std::span<std::pair<std::string_view, Enum> const> Table) {
    for (auto const& [Key, Value] : Table) {
        if (Key == Name) {
            return Value;
        }
    }
    return std::unexpected("未知枚举名: " + std::string(Name));
}

// 数值数组 → 各分量(校验长度与标量类型).
template<size_t N>
std::expected<std::array<double, N>, std::string> numbersFrom(infra::SerdeADT const& Value) {
    if (!Value.isArray() || Value.asArray().size() != N) {
        return std::unexpected("期望 [" + std::to_string(N) + "] 数值数组");
    }
    std::array<double, N> Out{};
    for (size_t I = 0; I < N; ++I) {
        auto V = infra::fromAdt<double>(Value.asArray()[I]);
        if (!V) {
            return std::unexpected(V.error());
        }
        Out[I] = *V;
    }
    return Out;
}

// 对象中取指定键的可选值.
infra::SerdeADT const* objectKey(infra::SerdeADT const& Object, std::string_view Key) {
    if (!Object.isObject()) {
        return nullptr;
    }
    for (auto const& [K, V] : Object.asObject()) {
        if (K == Key) {
            return &V;
        }
    }
    return nullptr;
}

} // namespace
} // namespace caelum::ui

// ==================== UI 值类型 fromAdt 特化 ================================
// 特化必须位于模板所属的 infra 命名空间; 类型全限定; 助手经
// caelum::ui:: 限定访问(未命名命名空间成员同 TU 内可限定).

namespace infra {

template<>
std::expected<Vec2f, std::string> fromAdt<Vec2f>(SerdeADT const& Value) {
    auto N = caelum::ui::numbersFrom<2>(Value);
    if (!N) return std::unexpected(N.error());
    return Vec2f{static_cast<float>((*N)[0]), static_cast<float>((*N)[1])};
}

template<>
std::expected<LinearColor4D, std::string> fromAdt<LinearColor4D>(SerdeADT const& Value) {
    // 数组形式: [r,g,b,a] 线性 0..1(兼容既有文件).
    if (Value.isArray()) {
        auto N = caelum::ui::numbersFrom<4>(Value);
        if (!N) return std::unexpected(N.error());
        return LinearColor4D{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                             static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
    }
    // 对象形式(规格): {r,g,b,a} 0..255 整数 → 归一化.
    if (!Value.isObject()) {
        return std::unexpected("期望 [r,g,b,a](0..1) 数组或 {r,g,b,a}(0..255) 对象");
    }
    std::expected<double, std::string> R, G, B, A;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "r") R = fromAdt<double>(Item);
        else if (Key == "g") G = fromAdt<double>(Item);
        else if (Key == "b") B = fromAdt<double>(Item);
        else if (Key == "a") A = fromAdt<double>(Item);
    }
    if (!R || !G || !B || !A) return std::unexpected("颜色字段缺失或类型错误");
    return LinearColor4D{static_cast<float>(*R / 255.0), static_cast<float>(*G / 255.0),
                         static_cast<float>(*B / 255.0), static_cast<float>(*A / 255.0)};
}

template<>
std::expected<caelum::Rect, std::string> fromAdt<caelum::Rect>(SerdeADT const& Value) {
    auto N = caelum::ui::numbersFrom<4>(Value);
    if (!N) return std::unexpected(N.error());
    return caelum::Rect{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                        static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
}

template<>
std::expected<caelum::EdgeInsets, std::string> fromAdt<caelum::EdgeInsets>(SerdeADT const& Value) {
    if (Value.isArray()) {
        auto N = caelum::ui::numbersFrom<4>(Value);
        if (!N) return std::unexpected(N.error());
        return caelum::EdgeInsets{static_cast<float>((*N)[0]), static_cast<float>((*N)[1]),
                                  static_cast<float>((*N)[2]), static_cast<float>((*N)[3])};
    }
    if (!Value.isObject()) return std::unexpected("期望 {left,top,right,bottom} 或 [l,t,r,b]");
    std::expected<double, std::string> L, T, R, B;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "left" || Key == "l") L = fromAdt<double>(Item);
        else if (Key == "top" || Key == "t") T = fromAdt<double>(Item);
        else if (Key == "right" || Key == "r") R = fromAdt<double>(Item);
        else if (Key == "bottom" || Key == "b") B = fromAdt<double>(Item);
    }
    if (!L || !T || !R || !B) return std::unexpected("边距字段缺失或类型错误");
    return caelum::EdgeInsets{static_cast<float>(*L), static_cast<float>(*T),
                              static_cast<float>(*R), static_cast<float>(*B)};
}

template<>
std::expected<caelum::ui::NineSliceInsets, std::string>
fromAdt<caelum::ui::NineSliceInsets>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望 {left,top,right,bottom} 对象");
    std::expected<double, std::string> L, T, R, B;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "left") L = fromAdt<double>(Item);
        else if (Key == "top") T = fromAdt<double>(Item);
        else if (Key == "right") R = fromAdt<double>(Item);
        else if (Key == "bottom") B = fromAdt<double>(Item);
    }
    if (!L || !T || !R || !B) return std::unexpected("nine-slice 字段缺失或类型错误");
    return caelum::ui::NineSliceInsets{static_cast<float>(*L), static_cast<float>(*T),
                                       static_cast<float>(*R), static_cast<float>(*B)};
}

template<>
std::expected<caelum::ui::RenderTransform, std::string>
fromAdt<caelum::ui::RenderTransform>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望渲染变换对象");
    caelum::ui::RenderTransform Out;
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "scale")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Scale = *N;
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "rotation")) {
        auto N = fromAdt<double>(*V); if (!N) return std::unexpected(N.error());
        Out.Rotation = static_cast<float>(*N);
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "translation")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Translation = *N;
    }
    if (SerdeADT const* V = caelum::ui::objectKey(Value, "pivot")) {
        auto N = fromAdt<Vec2f>(*V); if (!N) return std::unexpected(N.error());
        Out.Pivot = *N;
    }
    return Out;
}

// ---- 枚举特化(名字串; PascalCase 主名 + 旧 camelCase 别名) ----

template<>
std::expected<caelum::ui::EVisibility, std::string>
fromAdt<caelum::ui::EVisibility>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EVisibility> Table[] = {
        {"visible", caelum::ui::EVisibility::Visible},
        {"hidden", caelum::ui::EVisibility::Hidden},
        {"collapsed", caelum::ui::EVisibility::Collapsed},
    };
    return caelum::ui::enumFromName<caelum::ui::EVisibility>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EFlexDirection, std::string>
fromAdt<caelum::ui::EFlexDirection>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EFlexDirection> Table[] = {
        {"Row", caelum::ui::EFlexDirection::Row},
        {"RowReverse", caelum::ui::EFlexDirection::RowReverse},
        {"Column", caelum::ui::EFlexDirection::Column},
        {"ColumnReverse", caelum::ui::EFlexDirection::ColumnReverse},
        // 旧名(兼容)
        {"row", caelum::ui::EFlexDirection::Row},
        {"rowReverse", caelum::ui::EFlexDirection::RowReverse},
        {"column", caelum::ui::EFlexDirection::Column},
        {"columnReverse", caelum::ui::EFlexDirection::ColumnReverse},
    };
    return caelum::ui::enumFromName<caelum::ui::EFlexDirection>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EMainAxisAlignment, std::string>
fromAdt<caelum::ui::EMainAxisAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EMainAxisAlignment> Table[] = {
        {"Start", caelum::ui::EMainAxisAlignment::Start},
        {"Center", caelum::ui::EMainAxisAlignment::Center},
        {"End", caelum::ui::EMainAxisAlignment::End},
        {"SpaceBetween", caelum::ui::EMainAxisAlignment::SpaceBetween},
        {"SpaceAround", caelum::ui::EMainAxisAlignment::SpaceAround},
        {"SpaceEvenly", caelum::ui::EMainAxisAlignment::SpaceEvenly},
        // 旧名(兼容)
        {"start", caelum::ui::EMainAxisAlignment::Start},
        {"center", caelum::ui::EMainAxisAlignment::Center},
        {"end", caelum::ui::EMainAxisAlignment::End},
        {"spaceBetween", caelum::ui::EMainAxisAlignment::SpaceBetween},
        {"spaceAround", caelum::ui::EMainAxisAlignment::SpaceAround},
        {"spaceEvenly", caelum::ui::EMainAxisAlignment::SpaceEvenly},
    };
    return caelum::ui::enumFromName<caelum::ui::EMainAxisAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ECrossAxisAlignment, std::string>
fromAdt<caelum::ui::ECrossAxisAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ECrossAxisAlignment> Table[] = {
        {"Start", caelum::ui::ECrossAxisAlignment::Start},
        {"Center", caelum::ui::ECrossAxisAlignment::Center},
        {"End", caelum::ui::ECrossAxisAlignment::End},
        {"Stretch", caelum::ui::ECrossAxisAlignment::Stretch},
        // 旧名(兼容)
        {"start", caelum::ui::ECrossAxisAlignment::Start},
        {"center", caelum::ui::ECrossAxisAlignment::Center},
        {"end", caelum::ui::ECrossAxisAlignment::End},
        {"stretch", caelum::ui::ECrossAxisAlignment::Stretch},
    };
    return caelum::ui::enumFromName<caelum::ui::ECrossAxisAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EFlexOverflow, std::string>
fromAdt<caelum::ui::EFlexOverflow>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EFlexOverflow> Table[] = {
        {"Clip", caelum::ui::EFlexOverflow::Clip},
        {"Shrink", caelum::ui::EFlexOverflow::Shrink},
        // 旧名(兼容)
        {"clip", caelum::ui::EFlexOverflow::Clip},
        {"shrink", caelum::ui::EFlexOverflow::Shrink},
    };
    return caelum::ui::enumFromName<caelum::ui::EFlexOverflow>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EAlignment, std::string>
fromAdt<caelum::ui::EAlignment>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EAlignment> Table[] = {
        {"Start", caelum::ui::EAlignment::Start},
        {"Center", caelum::ui::EAlignment::Center},
        {"End", caelum::ui::EAlignment::End},
        {"Fill", caelum::ui::EAlignment::Fill},
        // 垂直语义别名(规格 VAlign 子集)
        {"Top", caelum::ui::EAlignment::Start},
        {"Bottom", caelum::ui::EAlignment::End},
        // 旧名(兼容)
        {"start", caelum::ui::EAlignment::Start},
        {"center", caelum::ui::EAlignment::Center},
        {"end", caelum::ui::EAlignment::End},
        {"fill", caelum::ui::EAlignment::Fill},
    };
    return caelum::ui::enumFromName<caelum::ui::EAlignment>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ETextOverflow, std::string>
fromAdt<caelum::ui::ETextOverflow>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ETextOverflow> Table[] = {
        {"Clip", caelum::ui::ETextOverflow::Clip},
        {"Ellipsis", caelum::ui::ETextOverflow::Ellipsis},
    };
    return caelum::ui::enumFromName<caelum::ui::ETextOverflow>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EImageFitMode, std::string>
fromAdt<caelum::ui::EImageFitMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EImageFitMode> Table[] = {
        {"Contain", caelum::ui::EImageFitMode::Contain},
        {"Cover", caelum::ui::EImageFitMode::Cover},
        {"Stretch", caelum::ui::EImageFitMode::Stretch},
        {"None", caelum::ui::EImageFitMode::None},
        {"Repeat", caelum::ui::EImageFitMode::Repeat},
        // 旧名(兼容)
        {"stretch", caelum::ui::EImageFitMode::Stretch},
        {"repeat", caelum::ui::EImageFitMode::Repeat},
        {"center", caelum::ui::EImageFitMode::Contain},
    };
    return caelum::ui::enumFromName<caelum::ui::EImageFitMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EImageLoading, std::string>
fromAdt<caelum::ui::EImageLoading>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EImageLoading> Table[] = {
        {"Eager", caelum::ui::EImageLoading::Eager},
        {"Lazy", caelum::ui::EImageLoading::Lazy},
    };
    return caelum::ui::enumFromName<caelum::ui::EImageLoading>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EIconPosition, std::string>
fromAdt<caelum::ui::EIconPosition>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EIconPosition> Table[] = {
        {"Left", caelum::ui::EIconPosition::Left},
        {"Right", caelum::ui::EIconPosition::Right},
        {"Top", caelum::ui::EIconPosition::Top},
        {"Bottom", caelum::ui::EIconPosition::Bottom},
    };
    return caelum::ui::enumFromName<caelum::ui::EIconPosition>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EButtonType, std::string>
fromAdt<caelum::ui::EButtonType>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EButtonType> Table[] = {
        {"Normal", caelum::ui::EButtonType::Normal},
        {"Primary", caelum::ui::EButtonType::Primary},
        {"Danger", caelum::ui::EButtonType::Danger},
    };
    return caelum::ui::enumFromName<caelum::ui::EButtonType>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EInputType, std::string>
fromAdt<caelum::ui::EInputType>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EInputType> Table[] = {
        {"Text", caelum::ui::EInputType::Text},
        {"Number", caelum::ui::EInputType::Number},
        {"Email", caelum::ui::EInputType::Email},
        {"Password", caelum::ui::EInputType::Password},
    };
    return caelum::ui::enumFromName<caelum::ui::EInputType>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EOrientation, std::string>
fromAdt<caelum::ui::EOrientation>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EOrientation> Table[] = {
        {"Horizontal", caelum::ui::EOrientation::Horizontal},
        {"Vertical", caelum::ui::EOrientation::Vertical},
    };
    return caelum::ui::enumFromName<caelum::ui::EOrientation>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EScrollMode, std::string>
fromAdt<caelum::ui::EScrollMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EScrollMode> Table[] = {
        {"Vertical", caelum::ui::EScrollMode::Vertical},
        {"Horizontal", caelum::ui::EScrollMode::Horizontal},
        {"Both", caelum::ui::EScrollMode::Both},
    };
    return caelum::ui::enumFromName<caelum::ui::EScrollMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EScrollbarPosition, std::string>
fromAdt<caelum::ui::EScrollbarPosition>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EScrollbarPosition> Table[] = {
        {"Right", caelum::ui::EScrollbarPosition::Right},
        {"Left", caelum::ui::EScrollbarPosition::Left},
    };
    return caelum::ui::enumFromName<caelum::ui::EScrollbarPosition>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EScaleStretch, std::string>
fromAdt<caelum::ui::EScaleStretch>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EScaleStretch> Table[] = {
        {"None", caelum::ui::EScaleStretch::None},
        {"Uniform", caelum::ui::EScaleStretch::Uniform},
        {"Fill", caelum::ui::EScaleStretch::Fill},
    };
    return caelum::ui::enumFromName<caelum::ui::EScaleStretch>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EStretchDirection, std::string>
fromAdt<caelum::ui::EStretchDirection>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EStretchDirection> Table[] = {
        {"Both", caelum::ui::EStretchDirection::Both},
        {"Horizontal", caelum::ui::EStretchDirection::Horizontal},
        {"Vertical", caelum::ui::EStretchDirection::Vertical},
    };
    return caelum::ui::enumFromName<caelum::ui::EStretchDirection>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::GridTrack, std::string>
fromAdt<caelum::ui::GridTrack>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望 {mode, size, weight} 对象");
    caelum::ui::GridTrack Out;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "mode") {
            if (!Item.isString()) return std::unexpected("mode 须为 Auto/Fixed/Star");
            if (Item.asString() == "Auto") Out.Mode = caelum::ui::ETrackMode::Auto;
            else if (Item.asString() == "Fixed") Out.Mode = caelum::ui::ETrackMode::Fixed;
            else if (Item.asString() == "Star") Out.Mode = caelum::ui::ETrackMode::Star;
            else return std::unexpected("未知轨道模式: " + Item.asString());
        } else if (Key == "size") {
            auto V = fromAdt<double>(Item);
            if (!V) return std::unexpected(V.error());
            Out.Size = static_cast<float>(*V);
        } else if (Key == "weight") {
            auto V = fromAdt<double>(Item);
            if (!V) return std::unexpected(V.error());
            Out.Weight = static_cast<float>(*V);
        }
    }
    return Out;
}

template<>
std::expected<caelum::ui::ESelectionMode, std::string>
fromAdt<caelum::ui::ESelectionMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ESelectionMode> Table[] = {
        {"None", caelum::ui::ESelectionMode::None},
        {"Single", caelum::ui::ESelectionMode::Single},
        {"Multiple", caelum::ui::ESelectionMode::Multiple},
    };
    return caelum::ui::enumFromName<caelum::ui::ESelectionMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ComboOption, std::string>
fromAdt<caelum::ui::ComboOption>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望 {label, value} 对象");
    caelum::ui::ComboOption Out;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "label") {
            if (!Item.isString()) return std::unexpected("label 须为字符串");
            Out.Label = Item.asString();
        } else if (Key == "value") {
            if (!Item.isString()) return std::unexpected("value 须为字符串");
            Out.Value = Item.asString();
        }
    }
    if (Out.Value.empty()) return std::unexpected("option 缺少 value");
    return Out;
}

template<>
std::expected<caelum::ui::TreeItemNode, std::string>
fromAdt<caelum::ui::TreeItemNode>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望 {id, label, expanded, children} 对象");
    caelum::ui::TreeItemNode Out;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "id") {
            if (!Item.isString()) return std::unexpected("id 须为字符串");
            Out.Id = Item.asString();
        } else if (Key == "label") {
            if (!Item.isString()) return std::unexpected("label 须为字符串");
            Out.Label = Item.asString();
        } else if (Key == "expanded") {
            auto V = fromAdt<bool>(Item);
            if (!V) return std::unexpected(V.error());
            Out.Expanded = *V;
        } else if (Key == "children") {
            auto Children = fromAdt<std::vector<caelum::ui::TreeItemNode>>(Item);
            if (!Children) return std::unexpected(Children.error());
            Out.Children = std::move(*Children);
        }
    }
    return Out;
}

template<>
std::expected<caelum::ui::LayoutPreset, std::string>
fromAdt<caelum::ui::LayoutPreset>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::LayoutPreset> Table[] = {
        {"TopLeft", caelum::ui::LayoutPreset::TopLeft},
        {"TopCenter", caelum::ui::LayoutPreset::TopCenter},
        {"TopRight", caelum::ui::LayoutPreset::TopRight},
        {"CenterLeft", caelum::ui::LayoutPreset::CenterLeft},
        {"Center", caelum::ui::LayoutPreset::Center},
        {"CenterRight", caelum::ui::LayoutPreset::CenterRight},
        {"BottomLeft", caelum::ui::LayoutPreset::BottomLeft},
        {"BottomCenter", caelum::ui::LayoutPreset::BottomCenter},
        {"BottomRight", caelum::ui::LayoutPreset::BottomRight},
        {"StretchTop", caelum::ui::LayoutPreset::StretchTop},
        {"StretchCenter", caelum::ui::LayoutPreset::StretchCenter},
        {"StretchBottom", caelum::ui::LayoutPreset::StretchBottom},
        {"StretchLeft", caelum::ui::LayoutPreset::StretchLeft},
        {"StretchMiddle", caelum::ui::LayoutPreset::StretchMiddle},
        {"StretchRight", caelum::ui::LayoutPreset::StretchRight},
        {"StretchAll", caelum::ui::LayoutPreset::StretchAll},
        // 旧名(兼容)
        {"topLeft", caelum::ui::LayoutPreset::TopLeft},
        {"topCenter", caelum::ui::LayoutPreset::TopCenter},
        {"topRight", caelum::ui::LayoutPreset::TopRight},
        {"centerLeft", caelum::ui::LayoutPreset::CenterLeft},
        {"center", caelum::ui::LayoutPreset::Center},
        {"centerRight", caelum::ui::LayoutPreset::CenterRight},
        {"bottomLeft", caelum::ui::LayoutPreset::BottomLeft},
        {"bottomCenter", caelum::ui::LayoutPreset::BottomCenter},
        {"bottomRight", caelum::ui::LayoutPreset::BottomRight},
        {"stretchTop", caelum::ui::LayoutPreset::StretchTop},
        {"stretchCenter", caelum::ui::LayoutPreset::StretchCenter},
        {"stretchBottom", caelum::ui::LayoutPreset::StretchBottom},
        {"stretchLeft", caelum::ui::LayoutPreset::StretchLeft},
        {"stretchMiddle", caelum::ui::LayoutPreset::StretchMiddle},
        {"stretchRight", caelum::ui::LayoutPreset::StretchRight},
        {"stretchAll", caelum::ui::LayoutPreset::StretchAll},
    };
    return caelum::ui::enumFromName<caelum::ui::LayoutPreset>(Value.asString(), Table);
}

// ---- TextView / EditorView 域枚举(PascalCase 枚举名) ----

template<>
std::expected<caelum::ui::ETextDirection, std::string>
fromAdt<caelum::ui::ETextDirection>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ETextDirection> Table[] = {
        {"Ltr", caelum::ui::ETextDirection::Ltr},
        {"Rtl", caelum::ui::ETextDirection::Rtl},
    };
    return caelum::ui::enumFromName<caelum::ui::ETextDirection>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EOverflowMode, std::string>
fromAdt<caelum::ui::EOverflowMode>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::EOverflowMode> Table[] = {
        {"Clip", caelum::ui::EOverflowMode::Clip},
        {"Ellipsis", caelum::ui::EOverflowMode::Ellipsis},
        {"Scroll", caelum::ui::EOverflowMode::Scroll},
    };
    return caelum::ui::enumFromName<caelum::ui::EOverflowMode>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ETextHAlign, std::string>
fromAdt<caelum::ui::ETextHAlign>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ETextHAlign> Table[] = {
        {"Start", caelum::ui::ETextHAlign::Start},
        {"Center", caelum::ui::ETextHAlign::Center},
        {"End", caelum::ui::ETextHAlign::End},
        {"Justify", caelum::ui::ETextHAlign::Justify},
    };
    return caelum::ui::enumFromName<caelum::ui::ETextHAlign>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ETextVAlign, std::string>
fromAdt<caelum::ui::ETextVAlign>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ETextVAlign> Table[] = {
        {"Top", caelum::ui::ETextVAlign::Top},
        {"Center", caelum::ui::ETextVAlign::Center},
        {"Bottom", caelum::ui::ETextVAlign::Bottom},
    };
    return caelum::ui::enumFromName<caelum::ui::ETextVAlign>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::ELineEnding, std::string>
fromAdt<caelum::ui::ELineEnding>(SerdeADT const& Value) {
    if (!Value.isString()) return std::unexpected("期望枚举名字符串");
    static constexpr std::pair<std::string_view, caelum::ui::ELineEnding> Table[] = {
        {"Lf", caelum::ui::ELineEnding::Lf},
        {"Crlf", caelum::ui::ELineEnding::Crlf},
        {"Cr", caelum::ui::ELineEnding::Cr},
        {"Auto", caelum::ui::ELineEnding::Auto},
    };
    return caelum::ui::enumFromName<caelum::ui::ELineEnding>(Value.asString(), Table);
}

template<>
std::expected<caelum::ui::EditorFoldedRange, std::string>
fromAdt<caelum::ui::EditorFoldedRange>(SerdeADT const& Value) {
    if (!Value.isObject()) return std::unexpected("期望 {start-line, end-line} 对象");
    caelum::ui::EditorFoldedRange Out;
    for (auto const& [Key, Item] : Value.asObject()) {
        auto V = fromAdt<int32_t>(Item);
        if (!V) return std::unexpected(V.error());
        if (Key == "start-line") Out.StartLine = *V;
        else if (Key == "end-line") Out.EndLine = *V;
    }
    return Out;
}

} // namespace infra

namespace caelum::ui {
namespace {

// "tooltip": 悬停提示文本 → 驻留句柄(补充方案 §2.3).
std::string applyTooltip(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isString()) return "期望字符串";
    static_cast<Widget*>(Base)->setTooltip(intern(Value.asString()));
    return {};
}

// "cursor": 悬停光标名(补充方案 §2.3; 与 ECursorShape 映射).
std::string applyCursor(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isString()) return "期望枚举名字符串";
    struct Entry { std::string_view Name; ECursorShape Shape; };
    static constexpr Entry Table[] = {
        {"arrow", ECursorShape::Arrow},      {"default", ECursorShape::Arrow},
        {"ibeam", ECursorShape::IBeam},      {"text", ECursorShape::IBeam},
        {"hand", ECursorShape::Hand},        {"pointer", ECursorShape::Hand},
        {"resizeX", ECursorShape::ResizeX},  {"resizeH", ECursorShape::ResizeX},
        {"resizeY", ECursorShape::ResizeY},  {"resizeV", ECursorShape::ResizeY},
        {"move", ECursorShape::Move},        {"wait", ECursorShape::Wait},
        {"notAllowed", ECursorShape::NotAllowed}, {"none", ECursorShape::Arrow},
    };
    for (Entry const& E : Table) {
        if (E.Name == Value.asString()) {
            static_cast<Widget*>(Base)->setCursorShapeOverride(E.Shape);
            return {};
        }
    }
    return "未知光标名: " + Value.asString();
}

// "events": { "on-click": "handler_id", ... } → 控件事件处理器(补充方案 §2.3).
std::string applyWidgetEvents(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) return "期望 events 对象";
    auto* WidgetPtr = static_cast<Widget*>(Base);
    for (auto const& [Key, Item] : Value.asObject()) {
        std::optional<EWidgetEvent> Event = widgetEventFromName(Key);
        if (!Event) return "未知控件事件 \"" + std::string(Key) + "\"";
        if (!Item.isString()) return "事件 \"" + std::string(Key) + "\" 的值须为处理器 id 字符串";
        WidgetPtr->setWidgetHandler(*Event, intern(Item.asString()));
    }
    return {};
}

// 顶层 "on-click" 等事件键(与 events 对象等价; 规格允许平铺写法).
template<EWidgetEvent Event>
std::string applyInlineEvent(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isString()) return "事件值须为处理器 id 字符串";
    static_cast<Widget*>(Base)->setWidgetHandler(Event, intern(Value.asString()));
    return {};
}

// "allow-clip": true = 允许被父容器/窗口裁切(默认); false = 可越界绘制.
std::string applyAllowClip(void* Base, infra::SerdeADT const& Value) {
    auto Allow = infra::fromAdt<bool>(Value);
    if (!Allow) return Allow.error();
    static_cast<Widget*>(Base)->setEnableOuterRender(!*Allow);
    return {};
}

// 通用 Widget 字段(任意类型先应用; 与注册表的具体表互补).
inline constexpr std::array CommonWidgetFields = {
    field<Widget, &Widget::setVisibility>("visible"),
    fieldValue<Widget, &Widget::setEnabled>("active"),
    fieldValue<Widget, &Widget::setMoveable>("moveable"),
    FieldSpec{"allow-clip", &applyAllowClip},
    field<Widget, &Widget::setTabOrder>("tab-order"),
    field<Widget, &Widget::setOpacity>("opacity"),
    fieldValue<Widget, &Widget::setAcceptEvents>("accept-events"),
    fieldValue<Widget, &Widget::setFocusable>("focusable"),
    fieldValue<Widget, &Widget::setEnableOuterRender>("enable-outer-render"),
    fieldValue<Widget, &Widget::setRenderTransform>("render-transform"),
    FieldSpec{"tooltip", &applyTooltip},
    FieldSpec{"cursor", &applyCursor},
    FieldSpec{"events", &applyWidgetEvents},
    FieldSpec{"on-click", &applyInlineEvent<EWidgetEvent::Click>},
    FieldSpec{"on-double-click", &applyInlineEvent<EWidgetEvent::DoubleClick>},
    FieldSpec{"on-pressed", &applyInlineEvent<EWidgetEvent::Pressed>},
    FieldSpec{"on-up", &applyInlineEvent<EWidgetEvent::Up>},
    FieldSpec{"on-hover-enter", &applyInlineEvent<EWidgetEvent::HoverEnter>},
    FieldSpec{"on-hover-leave", &applyInlineEvent<EWidgetEvent::HoverLeave>},
    FieldSpec{"on-focus", &applyInlineEvent<EWidgetEvent::Focus>},
    FieldSpec{"on-blur", &applyInlineEvent<EWidgetEvent::Blur>},
    FieldSpec{"on-change", &applyInlineEvent<EWidgetEvent::Change>},
    FieldSpec{"on-commit", &applyInlineEvent<EWidgetEvent::Commit>},
    FieldSpec{"on-submit", &applyInlineEvent<EWidgetEvent::Submit>},
    FieldSpec{"on-scroll", &applyInlineEvent<EWidgetEvent::Scroll>},
    FieldSpec{"on-ready", &applyInlineEvent<EWidgetEvent::Ready>},
    FieldSpec{"on-load", &applyInlineEvent<EWidgetEvent::Loaded>},
    FieldSpec{"on-error", &applyInlineEvent<EWidgetEvent::Error>},
    FieldSpec{"on-expand", &applyInlineEvent<EWidgetEvent::Expand>},
    FieldSpec{"on-select", &applyInlineEvent<EWidgetEvent::Select>},
    FieldSpec{"on-item-click", &applyInlineEvent<EWidgetEvent::ItemClick>},
    FieldSpec{"on-selection-change", &applyInlineEvent<EWidgetEvent::SelectionChange>},
    FieldSpec{"on-play", &applyInlineEvent<EWidgetEvent::Play>},
    FieldSpec{"on-pause", &applyInlineEvent<EWidgetEvent::Pause>},
    FieldSpec{"on-end", &applyInlineEvent<EWidgetEvent::End>},
    FieldSpec{"on-time-update", &applyInlineEvent<EWidgetEvent::TimeUpdate>},
    FieldSpec{"on-pick", &applyInlineEvent<EWidgetEvent::Pick>},
    FieldSpec{"on-hover", &applyInlineEvent<EWidgetEvent::Hover>},
    FieldSpec{"on-text-selected", &applyInlineEvent<EWidgetEvent::TextSelected>},
    FieldSpec{"on-copy", &applyInlineEvent<EWidgetEvent::Copy>},
    FieldSpec{"on-search-result", &applyInlineEvent<EWidgetEvent::SearchResult>},
    FieldSpec{"on-cursor-change", &applyInlineEvent<EWidgetEvent::CursorChange>},
    FieldSpec{"on-undo", &applyInlineEvent<EWidgetEvent::Undo>},
    FieldSpec{"on-redo", &applyInlineEvent<EWidgetEvent::Redo>},
    FieldSpec{"on-save", &applyInlineEvent<EWidgetEvent::Save>},
    FieldSpec{"on-camera-change", &applyInlineEvent<EWidgetEvent::CameraChange>},
    FieldSpec{"on-resize", &applyInlineEvent<EWidgetEvent::Resize>},
    // 兼容旧键(告警由 applyFields 的统一未知键路径承担; 这里保留别名直达).
    fieldValue<Widget, &Widget::setEnabled>("enabled"),
    fieldValue<Widget, &Widget::setAcceptEvents>("acceptEvents"),
    fieldValue<Widget, &Widget::setEnableOuterRender>("enableOuterRender"),
    fieldValue<Widget, &Widget::setRenderTransform>("renderTransform"),
};

// ============================ 建树执行链 =====================================

struct BuildState {
    UILoadOptions const& Options;
    std::vector<std::string>& Warnings;
    std::vector<std::string>& Errors;
    size_t NodeCount = 0;
};

// 应用两张字段表(具体表优先, 通用表兜底); 两表都不认识的键 → 告警一次
// (前向兼容); setter 抛出的校验异常 → 转为告警(单字段失败不毁整棵树).
void applyFields(void* Base, infra::SerdeADT const& Object,
                 std::span<FieldSpec const> Specific, std::span<FieldSpec const> Common,
                 std::string const& Path, BuildState& State) {
    for (auto const& [Key, Value] : Object.asObject()) {
        // 结构键由调用方处理, 不参与字段表匹配.
        if (Key == "type" || Key == "id" || Key == "name" || Key == "children" || Key == "slot") {
            continue;
        }
        FieldSpec const* Match = nullptr;
        for (FieldSpec const& Spec : Specific) {
            if (Spec.Name == Key) { Match = &Spec; break; }
        }
        if (!Match) {
            for (FieldSpec const& Spec : Common) {
                if (Spec.Name == Key) { Match = &Spec; break; }
            }
        }
        if (!Match) {
            State.Warnings.push_back(Path + "." + std::string(Key) + ": 未知字段(前向兼容, 已忽略)");
            continue;
        }
        try {
            std::string Error = Match->Apply(Base, Value);
            if (!Error.empty()) {
                State.Warnings.push_back(Path + "." + std::string(Key) + ": " + Error);
            }
        } catch (std::exception const& E) {
            State.Warnings.push_back(Path + "." + std::string(Key) + ": 字段校验失败: " + E.what());
        }
    }
}

// 类型名查找(含旧名别名; 命中别名时记告警).
UIWidgetRegistry::TypeEntry const* findType(std::string_view Name, BuildState& State,
                                            std::string const& Path) {
    if (auto* Entry = UIWidgetRegistry::instance().find(Name)) {
        return Entry;
    }
    for (size_t I = 0; I < UIWidgetRegistry::instance().typeCount(); ++I) {
        UIWidgetRegistry::TypeEntry const* Entry = UIWidgetRegistry::instance().at(I);
        if (!Entry) {
            continue;
        }
        for (std::string_view Alias : Entry->Aliases) {
            if (Alias == Name) {
                State.Warnings.push_back(Path + ": 类型名 \"" + std::string(Name) +
                                         "\" 已弃用, 请改用 \"" + std::string(Entry->Name) + "\"");
                return Entry;
            }
        }
    }
    return nullptr;
}

// 递归建节点; 失败/降级返回 nullptr(不崩溃, §7.6).
std::unique_ptr<Widget> buildNode(infra::SerdeADT const& Object, std::string const& Path,
                                  size_t Depth, BuildState& State) {
    if (!Object.isObject()) {
        State.Warnings.push_back(Path + ": 节点须为对象");
        return nullptr;
    }
    if (++State.NodeCount > State.Options.MaxNodes) {
        State.Warnings.push_back(Path + ": 节点数超上限, 跳过");
        return nullptr;
    }
    if (Depth > State.Options.MaxDepth) {
        State.Warnings.push_back(Path + ": 树深超上限, 跳过");
        return nullptr;
    }
    infra::SerdeADT const* TypeValue = objectKey(Object, "type");
    if (!TypeValue || !TypeValue->isString()) {
        State.Warnings.push_back(Path + ": 缺少 \"type\"");
        return nullptr;
    }
    UIWidgetRegistry::TypeEntry const* Entry = findType(TypeValue->asString(), State, Path);
    if (!Entry) {
        State.Warnings.push_back(Path + ": 未知控件类型 \"" + std::string(TypeValue->asString()) + "\"");
        return nullptr;
    }
    std::unique_ptr<Widget> WidgetPtr = Entry->Create();
    if (!WidgetPtr) {
        return nullptr;
    }

    // 结构键: id / name(规格公共属性 "name" 与既有 "id" 同义, 先赋, 供字段错误路径可读).
    infra::SerdeADT const* IdValue = objectKey(Object, "id");
    if (!IdValue) {
        IdValue = objectKey(Object, "name");
    }
    if (IdValue) {
        if (IdValue->isString()) {
            WidgetPtr->setId(intern(IdValue->asString()));
        }
    }

    // 通用字段 → 类型字段(应用器触发失效传播, 未挂接状态安全).
    applyFields(WidgetPtr.get(), Object, Entry->Fields, CommonWidgetFields, Path, State);

    // children 递归(先建子后挂接; 挂接失败即丢弃并告警).
    // 插槽字段必须在挂接之后应用 —— 挂接前子控件的 slot() 尚不存在(空指针):
    // 顺序 = 建控件 → 应用控件字段 → 挂接(建 slot) → 用父类型插槽表应用 slot.
    // 规格: slot 必须显式携带 type(PascalCase), 与父容器要求不符 = 加载错误.
    if (infra::SerdeADT const* ChildrenValue = objectKey(Object, "children")) {
        if (ChildrenValue->isArray()) {
            size_t Index = 0;
            for (infra::SerdeADT const& ChildAdt : ChildrenValue->asArray()) {
                std::string const ChildPath = Path + ".children[" + std::to_string(Index++) + "]";
                std::unique_ptr<Widget> Child = buildNode(ChildAdt, ChildPath, Depth + 1, State);
                if (!Child) {
                    continue;
                }
                infra::SerdeADT const* SlotValue = objectKey(ChildAdt, "slot");
                if (SlotValue) {
                    // 校验 slot.type 与父容器兼容(规格: slot 必须显式携带 type;
                    // 缺省按父容器类型解析并告警 —— 兼容旧文件; 显式不符 = 加载错误).
                    if (SlotValue->isObject()) {
                        if (infra::SerdeADT const* SlotType = objectKey(*SlotValue, "type")) {
                            if (!SlotType->isString() ||
                                (Entry->SlotTypeName.empty() ||
                                 SlotType->asString() != Entry->SlotTypeName)) {
                                State.Errors.push_back(
                                    ChildPath + ".slot: 插槽类型与父容器 \"" + std::string(Entry->Name) +
                                    "\" 不匹配(期望 \"" + std::string(Entry->SlotTypeName) + "\")");
                                continue;   // 规格: 不匹配 = 加载错误, 丢弃该子节点.
                            }
                        } else if (!Entry->SlotTypeName.empty()) {
                            State.Warnings.push_back(
                                ChildPath + ".slot: 缺少 \"type\"(按父容器 \"" +
                                std::string(Entry->SlotTypeName) + "\" 解析)");
                        }
                    }
                }
                Widget* ChildPtr = Child.get();
                if (!WidgetPtr->attachChild(std::move(Child))) {
                    State.Warnings.push_back(Path + ": 叶子控件不接受子级, 子级已丢弃");
                    continue;
                }
                if (SlotValue) {
                    if (SlotValue->isObject() && ChildPtr->slot() && !Entry->SlotFields.empty()) {
                        applyFields(ChildPtr->slot(), *SlotValue, Entry->SlotFields, {},
                                    ChildPath + ".slot", State);
                    }
                }
            }
        }
    }
    // 结构校验(容器级: Grid 重叠/越界等) → 加载错误.
    for (std::string& Error : WidgetPtr->validateStructure()) {
        State.Errors.push_back(Path + ": " + std::move(Error));
    }
    return WidgetPtr;
}

} // namespace

// ============================ 公开入口 ======================================

std::expected<UILoadResult, std::string> UILoader::load(infra::SerdeADT const& Adt,
                                                        UILoadOptions const& Options) {
    UILoadResult Result;
    BuildState State{Options, Result.Warnings, Result.Errors};
    infra::SerdeADT const* RootValue = objectKey(Adt, "root");
    if (!RootValue || !RootValue->isObject()) {
        return std::unexpected("缺少 \"root\" 对象");
    }
    if (infra::SerdeADT const* Schema = objectKey(Adt, "schema")) {
        // 对象 = 窗口元数据(补充方案 §4): 由 UIWindowLoader 解析, 这里放行;
        // 字符串 = 旧版版本号(兼容 AssetBinding 的 "pictor.ui/1").
        if (Schema->isString() && Schema->asString() != "pictor.ui/1") {
            State.Warnings.push_back("schema: 未知版本 \"" + Schema->asString() + "\"");
        }
    }
    Result.Root = buildNode(*RootValue, "root", 0, State);
    if (!Result.Root) {
        return std::unexpected("root 节点加载失败(见告警)");
    }
    return Result;
}

std::expected<UILoadResult, std::string> UILoader::loadFile(std::string_view Path,
                                                            UILoadOptions const& Options) {
    std::ifstream File(std::string(Path), std::ios::binary);
    if (!File) {
        return std::unexpected("无法打开文件: " + std::string(Path));
    }
    std::ostringstream Buffer;
    Buffer << File.rdbuf();
    infra::SerdeADT Adt;
    try {
        infra::SerdeJsonEngine Engine;   // 纯头文件, 不拖入 INI/TOML 引擎
        Adt = Engine.parse(Buffer.str());
    } catch (std::exception const& E) {
        return std::unexpected(std::string("JSON 解析失败: ") + E.what());
    }
    return load(Adt, Options);
}

} // namespace caelum::ui
