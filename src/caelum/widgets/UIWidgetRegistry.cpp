// UIWidgetRegistry.cpp — 全类型字段表与注册(集中一处: 一眼看全 UI 格式).
//
// 加字段: 控件类加成员/setter + 表里加一行 field(...) —— 零宏, 加载器零改动.

#include <caelum/widgets/UIWidgetRegistry.hpp>

#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/widgets/Panel.hpp>
#include <caelum/widgets/TextWidget.hpp>

#include <array>

namespace caelum::ui {
namespace {

// ============================ 控件字段表 ====================================

inline constexpr std::array ButtonFields = {
    field<Button, &Button::setBackgroundColor>("background"),
    field<Button, &Button::setHoverColor>("hover"),
    field<Button, &Button::setPressedColor>("pressed"),
    field<Button, &Button::setDisabledColor>("disabled"),
    field<Button, &Button::setBorderColor>("border"),
    field<Button, &Button::setBorderThickness>("borderThickness"),
    field<Button, &Button::setCornerRadius>("cornerRadius"),
    fieldValue<Button, &Button::setPadding>("padding"),
};

inline constexpr std::array FlexibleBoxFields = {
    field<FlexibleBox, &FlexibleBox::setDirection>("direction"),
    field<FlexibleBox, &FlexibleBox::setMainAxisAlignment>("mainAxisAlignment"),
    field<FlexibleBox, &FlexibleBox::setCrossAxisAlignment>("crossAxisAlignment"),
    field<FlexibleBox, &FlexibleBox::setOverflow>("overflow"),
    field<FlexibleBox, &FlexibleBox::setSpacing>("spacing"),
};

inline constexpr std::array TextWidgetFields = {
    fieldValue<TextWidget, &TextWidget::setText>("text"),
    fieldValue<TextWidget, &TextWidget::setFontPath>("fontPath"),
    field<TextWidget, &TextWidget::setColor>("color"),
    field<TextWidget, &TextWidget::setFontSize>("fontSize"),
    field<TextWidget, &TextWidget::setMaxWidth>("maxWidth"),
    fieldValue<TextWidget, &TextWidget::setEnableTextOuter>("enableTextOuter"),
};

inline constexpr std::array PanelFields = {
    field<Panel, &Panel::setBackgroundColor>("background"),
    field<Panel, &Panel::setCornerRadius>("cornerRadius"),
};

inline constexpr std::array ImageWidgetFields = {
    field<ImageWidget, &ImageWidget::setSize>("size"),
    field<ImageWidget, &ImageWidget::setPosition>("position"),
    field<ImageWidget, &ImageWidget::setFillMode>("fillMode"),
    field<ImageWidget, &ImageWidget::setSourceUV>("sourceUV"),
    fieldValue<ImageWidget, &ImageWidget::setClipToBounds>("clipToBounds"),
};

// ============================ 复合字段应用器 ================================

// "anchors": {min:[x,y], max:[x,y]} → CanvasSlot::setAnchors(min, max).
std::string applyAnchors(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) {
        return "期望 {min:[x,y], max:[x,y]} 对象";
    }
    std::expected<Vec2f, std::string> Min, Max;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "min") Min = fromAdt<Vec2f>(Item);
        else if (Key == "max") Max = fromAdt<Vec2f>(Item);
    }
    if (!Min) return Min.error();
    if (!Max) return Max.error();
    static_cast<CanvasSlot*>(Base)->setAnchors(*Min, *Max);
    return {};
}

// "offsets": {start:[x,y], end:[x,y]} → CanvasSlot::setOffsets.
std::string applyOffsets(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) {
        return "期望 {start:[x,y], end:[x,y]} 对象";
    }
    std::expected<Vec2f, std::string> Start, End;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "start") Start = fromAdt<Vec2f>(Item);
        else if (Key == "end") End = fromAdt<Vec2f>(Item);
    }
    if (!Start) return Start.error();
    if (!End) return End.error();
    static_cast<CanvasSlot*>(Base)->setOffsets(*Start, *End);
    return {};
}

// "layout": 16 预设名 → PanelSlot::setLayout(预设对应的 Layout).
std::string applyLayoutPreset(void* Base, infra::SerdeADT const& Value) {
    auto Preset = fromAdt<LayoutPreset>(Value);
    if (!Preset) return Preset.error();
    Layout L;
    L.setPreset(*Preset);
    static_cast<PanelSlot*>(Base)->setLayout(L);
    return {};
}

// "alignSelf": 交叉轴对齐名(缺省随容器; JSON 不含此键即缺省).
std::string applyAlignSelf(void* Base, infra::SerdeADT const& Value) {
    auto Align = fromAdt<ECrossAxisAlignment>(Value);
    if (!Align) return Align.error();
    static_cast<FlexibleSlot*>(Base)->setAlignSelf(*Align);
    return {};
}

// ============================ 插槽字段表 ====================================

inline constexpr std::array LeafSlotFields = {
    fieldValue<LeafSlot, &LeafSlot::setPadding>("padding"),
    field<LeafSlot, &LeafSlot::setHorizontalAlignment>("horizontalAlignment"),
    field<LeafSlot, &LeafSlot::setVerticalAlignment>("verticalAlignment"),
    fieldValue<LeafSlot, &LeafSlot::setLayoutEnabled>("layoutEnabled"),
};

inline constexpr std::array CanvasSlotFields = {
    field<CanvasSlot, &CanvasSlot::setPosition>("position"),
    field<CanvasSlot, &CanvasSlot::setSize>("size"),
    field<CanvasSlot, &CanvasSlot::setAlignment>("alignment"),
    field<CanvasSlot, &CanvasSlot::setRotation>("rotation"),
    field<CanvasSlot, &CanvasSlot::setZOrder>("zOrder"),
    FieldSpec{"anchors", &applyAnchors},
    FieldSpec{"offsets", &applyOffsets},
    FieldSpec{"layout", &applyLayoutPreset},
    fieldValue<PanelSlot, &PanelSlot::setAutoSize>("autoSize"),
};

inline constexpr std::array FlexibleSlotFields = {
    field<FlexibleSlot, &FlexibleSlot::setFlexGrow>("flexGrow"),
    field<FlexibleSlot, &FlexibleSlot::setFlexBasis>("flexBasis"),
    field<FlexibleSlot, &FlexibleSlot::setFlexShrink>("flexShrink"),
    FieldSpec{"alignSelf", &applyAlignSelf},
    fieldValue<FlexibleSlot, &FlexibleSlot::setMargin>("margin"),
};

// ============================ 注册 ==========================================

struct RegisterAllUITypes {
    RegisterAllUITypes() {
        registerWidget<CanvasPanel>("Canvas", {}, CanvasSlotFields);
        registerWidget<FlexibleBox>("FlexBox", FlexibleBoxFields, FlexibleSlotFields);
        registerWidget<HorizontalBox>("HBox", FlexibleBoxFields, FlexibleSlotFields);
        registerWidget<VerticalBox>("VBox", FlexibleBoxFields, FlexibleSlotFields);
        registerWidget<Button>("Button", ButtonFields, LeafSlotFields);
        registerWidget<Panel>("Panel", PanelFields, LeafSlotFields);
        registerWidget<TextWidget>("TextWidget", TextWidgetFields, LeafSlotFields);
        registerWidget<ImageWidget>("ImageWidget", ImageWidgetFields, LeafSlotFields);
    }
} const GRegisterAllUITypes;

} // namespace

UIWidgetRegistry& UIWidgetRegistry::instance() noexcept {
    static UIWidgetRegistry Registry;
    return Registry;
}

void UIWidgetRegistry::add(TypeEntry Entry) {
    Types.push_back(Entry);
}

UIWidgetRegistry::TypeEntry const* UIWidgetRegistry::find(std::string_view Name) const noexcept {
    for (TypeEntry const& Entry : Types) {
        if (Entry.Name == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

} // namespace caelum::ui
