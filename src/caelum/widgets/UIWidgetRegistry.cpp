// UIWidgetRegistry.cpp — 全类型字段表与注册(集中一处: 一眼看全 UI 格式).
//
// 加字段: 控件类加成员/setter + 表里加一行 field(...) —— 零宏, 加载器零改动.
// json 命名契约: 字段键 kebab-case("flex-grow"), 类型名与枚举值 PascalCase
// ("CanvasPanel" / "StretchAll")。旧 camelCase 类型名经 Aliases 兼容(告警)。

#include <caelum/widgets/UIWidgetRegistry.hpp>

#include <caelum/layout/GridSlot.hpp>
#include <caelum/widgets/Border.hpp>
#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/CanvasPanel.hpp>
#include <caelum/widgets/Checkbox.hpp>
#include <caelum/widgets/ComboBox.hpp>
#include <caelum/widgets/EditorView.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/Grid.hpp>
#include <caelum/widgets/Hyperlink.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/widgets/ListView.hpp>
#include <caelum/widgets/LoadingIndicator.hpp>
#include <caelum/widgets/Panel.hpp>
#include <caelum/widgets/ProgressBar.hpp>
#include <caelum/widgets/RadioButton.hpp>
#include <caelum/widgets/RingLoader.hpp>
#include <caelum/widgets/SafeZone.hpp>
#include <caelum/widgets/ScaleBox.hpp>
#include <caelum/widgets/ScrollBox.hpp>
#include <caelum/widgets/SizeBox.hpp>
#include <caelum/widgets/Slider.hpp>
#include <caelum/widgets/StackPanel.hpp>
#include <caelum/widgets/TextInput.hpp>
#include <caelum/widgets/TextView.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <caelum/widgets/TileView.hpp>
#include <caelum/widgets/TreeView.hpp>

#include <array>

namespace caelum::ui {
namespace {

// ============================ 控件字段表 ====================================

// 前置声明(复合字段应用器定义在表后; 表引用函数指针).
std::string applyOrientation(void* Base, infra::SerdeADT const& Value);
std::string applyMin(void* Base, infra::SerdeADT const& Value);
std::string applyMax(void* Base, infra::SerdeADT const& Value);
std::string applyItems(void* Base, infra::SerdeADT const& Value);
std::string applyTextCursor(void* Base, infra::SerdeADT const& Value);
std::string applyTextSelection(void* Base, infra::SerdeADT const& Value);
template<void (Grid::*Setter)(std::vector<GridTrack>)>
std::string applyGridTracks(void* Base, infra::SerdeADT const& Value);

inline constexpr std::array ButtonFields = {
    fieldValue<Button, &Button::setText>("text"),
    fieldValue<Button, &Button::setIcon>("icon"),
    field<Button, &Button::setIconSize>("icon-size"),
    field<Button, &Button::setIconPosition>("icon-position"),
    field<Button, &Button::setIconTextSpacing>("icon-text-spacing"),
    field<Button, &Button::setFontSize>("font-size"),
    field<Button, &Button::setFontWeight>("font-weight"),
    field<Button, &Button::setTextColor>("text-color"),
    field<Button, &Button::setBackgroundColor>("background-color"),
    field<Button, &Button::setHoverColor>("hover-background-color"),
    field<Button, &Button::setPressedColor>("pressed-background-color"),
    field<Button, &Button::setDisabledColor>("disabled-background-color"),
    field<Button, &Button::setBorderColor>("border-color"),
    field<Button, &Button::setBorderThickness>("border-thickness"),
    field<Button, &Button::setCornerRadius>("corner-radius"),
    fieldValue<Button, &Button::setPadding>("padding"),
    field<Button, &Button::setMinSize>("min-size"),
    field<Button, &Button::setMinWidth>("min-width"),
    field<Button, &Button::setMinHeight>("min-height"),
    field<Button, &Button::setButtonType>("button-type"),
    fieldValue<Button, &Button::setRepeat>("repeat"),
};

inline constexpr std::array CanvasPanelFields = {
    field<CanvasPanel, &CanvasPanel::setBackground>("background"),
    field<CanvasPanel, &CanvasPanel::setBackgroundTop>("background-top"),
    field<CanvasPanel, &CanvasPanel::setBackgroundBottom>("background-bottom"),
    fieldValue<CanvasPanel, &CanvasPanel::setClipChildren>("clip-children"),
};

inline constexpr std::array FlexibleBoxFields = {
    field<FlexibleBox, &FlexibleBox::setDirection>("direction"),
    field<FlexibleBox, &FlexibleBox::setMainAxisAlignment>("justify"),
    field<FlexibleBox, &FlexibleBox::setCrossAxisAlignment>("align"),
    field<FlexibleBox, &FlexibleBox::setOverflow>("overflow"),
    field<FlexibleBox, &FlexibleBox::setSpacing>("spacing"),
    fieldValue<FlexibleBox, &FlexibleBox::setWrap>("wrap"),
    // 别名(描述性命名)
    field<FlexibleBox, &FlexibleBox::setMainAxisAlignment>("main-axis-alignment"),
    field<FlexibleBox, &FlexibleBox::setCrossAxisAlignment>("cross-axis-alignment"),
};

inline constexpr std::array TextWidgetFields = {
    fieldValue<TextWidget, &TextWidget::setText>("text"),
    fieldValue<TextWidget, &TextWidget::setFontPath>("font"),
    fieldValue<TextWidget, &TextWidget::setRollbackFont>("rollback-font"),
    fieldValue<TextWidget, &TextWidget::setFontFamily>("font-family"),
    field<TextWidget, &TextWidget::setColor>("font-color"),
    field<TextWidget, &TextWidget::setFontSize>("font-size"),
    field<TextWidget, &TextWidget::setFontWeight>("font-weight"),
    field<TextWidget, &TextWidget::setBackgroundColor>("background-color"),
    field<TextWidget, &TextWidget::setLineHeight>("line-height"),
    field<TextWidget, &TextWidget::setHorizontalAlignment>("horizontal-alignment"),
    field<TextWidget, &TextWidget::setVerticalAlignment>("vertical-alignment"),
    fieldValue<TextWidget, &TextWidget::setWordWrap>("word-wrap"),
    field<TextWidget, &TextWidget::setOverflow>("overflow"),
    field<TextWidget, &TextWidget::setMaxWidth>("max-width"),
    fieldValue<TextWidget, &TextWidget::setEnableTextOuter>("enable-text-outer"),
};

inline constexpr std::array PanelFields = {
    field<Panel, &Panel::setBackgroundColor>("background"),
    field<Panel, &Panel::setCornerRadius>("corner-radius"),
};

inline constexpr std::array ImageWidgetFields = {
    fieldValue<ImageWidget, &ImageWidget::setSource>("source"),
    field<ImageWidget, &ImageWidget::setFitMode>("fit"),
    field<ImageWidget, &ImageWidget::setFitAnchor>("fit-anchor"),
    fieldValue<ImageWidget, &ImageWidget::setPreserveAspect>("preserve-aspect"),
    field<ImageWidget, &ImageWidget::setTint>("tint"),
    field<ImageWidget, &ImageWidget::setNineSlice>("nine-slice"),
    fieldValue<ImageWidget, &ImageWidget::setWhiteTransparent>("white-transparent"),
    fieldValue<ImageWidget, &ImageWidget::setAlt>("alt"),
    field<ImageWidget, &ImageWidget::setLoading>("loading"),
    field<ImageWidget, &ImageWidget::setSize>("size"),
    field<ImageWidget, &ImageWidget::setPosition>("position"),
    field<ImageWidget, &ImageWidget::setSourceUV>("source-uv"),
    fieldValue<ImageWidget, &ImageWidget::setClipToBounds>("clip-to-bounds"),
};

inline constexpr std::array RingLoaderFields = {
    fieldValue<RingLoader, &RingLoader::setSpinning>("spinning"),
    field<RingLoader, &RingLoader::setColor>("color"),
    field<RingLoader, &RingLoader::setThickness>("thickness"),
    field<RingLoader, &RingLoader::setSpeed>("speed"),
    field<RingLoader, &RingLoader::setPreferredSize>("preferred-size"),
};

inline constexpr std::array LoadingIndicatorFields = {
    fieldValue<LoadingIndicator, &LoadingIndicator::setLoading>("loading"),
    field<LoadingIndicator, &LoadingIndicator::setProgress>("progress"),
    fieldValue<LoadingIndicator, &LoadingIndicator::setIndeterminate>("indeterminate"),
    fieldValue<LoadingIndicator, &LoadingIndicator::setText>("text"),
    fieldValue<LoadingIndicator, &LoadingIndicator::setBlockInput>("block-input"),
    field<LoadingIndicator, &LoadingIndicator::setOverlayColor>("overlay-color"),
    field<LoadingIndicator, &LoadingIndicator::setSpinnerSize>("spinner-size"),
};

inline constexpr std::array HyperlinkFields = {
    fieldValue<Hyperlink, &Hyperlink::setUrl>("url"),
    fieldValue<Hyperlink, &Hyperlink::setOpenInNew>("open-in-new"),
    fieldValue<Hyperlink, &Hyperlink::setUnderline>("underline"),
    field<Hyperlink, &Hyperlink::setColor>("color"),
    field<Hyperlink, &Hyperlink::setHoverColor>("hover-color"),
    field<Hyperlink, &Hyperlink::setVisitedColor>("visited-color"),
};

inline constexpr std::array CheckboxFields = {
    fieldValue<Checkbox, &Checkbox::setChecked>("checked"),
    fieldValue<Checkbox, &Checkbox::setIndeterminate>("indeterminate"),
    fieldValue<Checkbox, &Checkbox::setLabel>("label"),
};

inline constexpr std::array RadioButtonFields = {
    fieldValue<RadioButton, &RadioButton::setGroup>("group"),
    fieldValue<RadioButton, &RadioButton::setValue>("value"),
    fieldValue<RadioButton, &RadioButton::setChecked>("checked"),
    fieldValue<RadioButton, &RadioButton::setLabel>("label"),
};

inline constexpr std::array SliderFields = {
    FieldSpec{"min", &applyMin},
    FieldSpec{"max", &applyMax},
    field<Slider, &Slider::setValue>("value"),
    field<Slider, &Slider::setStep>("step"),
    FieldSpec{"orientation", &applyOrientation},
    fieldValue<Slider, &Slider::setShowValue>("show-value"),
    fieldValue<Slider, &Slider::setContinuous>("continuous"),
};

inline constexpr std::array ProgressBarFields = {
    FieldSpec{"min", &applyMin},
    FieldSpec{"max", &applyMax},
    field<ProgressBar, &ProgressBar::setValue>("value"),
    fieldValue<ProgressBar, &ProgressBar::setIndeterminate>("indeterminate"),
    FieldSpec{"orientation", &applyOrientation},
    fieldValue<ProgressBar, &ProgressBar::setShowText>("show-text"),
    field<ProgressBar, &ProgressBar::setBarColor>("bar-color"),
    field<ProgressBar, &ProgressBar::setBackgroundColor>("background-color"),
};

inline constexpr std::array TextInputFields = {
    fieldValue<TextInput, &TextInput::setValue>("value"),
    fieldValue<TextInput, &TextInput::setPlaceholder>("placeholder"),
    fieldValue<TextInput, &TextInput::setEditable>("editable"),
    fieldValue<TextInput, &TextInput::setMultiline>("multiline"),
    field<TextInput, &TextInput::setMaxLength>("max-length"),
    field<TextInput, &TextInput::setInputType>("input-type"),
    fieldValue<TextInput, &TextInput::setSelectAllOnFocus>("select-all-on-focus"),
    field<TextInput, &TextInput::setFontSize>("font-size"),
    field<TextInput, &TextInput::setTextColor>("text-color"),
    field<TextInput, &TextInput::setBackgroundColor>("background-color"),
    fieldValue<TextInput, &TextInput::setPadding>("padding"),
    field<TextInput, &TextInput::setPreferredSize>("preferred-size"),
};

inline constexpr std::array GridFields = {
    FieldSpec{"row-definitions", &applyGridTracks<&Grid::setRowDefinitions>},
    FieldSpec{"column-definitions", &applyGridTracks<&Grid::setColumnDefinitions>},
    field<Grid, &Grid::setRowGap>("row-gap"),
    field<Grid, &Grid::setColumnGap>("column-gap"),
};

inline constexpr std::array SizeBoxFields = {
    field<SizeBox, &SizeBox::setWidth>("width"),
    field<SizeBox, &SizeBox::setHeight>("height"),
    field<SizeBox, &SizeBox::setMinWidth>("min-width"),
    field<SizeBox, &SizeBox::setMinHeight>("min-height"),
    field<SizeBox, &SizeBox::setMaxWidth>("max-width"),
    field<SizeBox, &SizeBox::setMaxHeight>("max-height"),
};

inline constexpr std::array ScaleBoxFields = {
    field<ScaleBox, &ScaleBox::setScale>("scale"),
    field<ScaleBox, &ScaleBox::setStretch>("stretch"),
    field<ScaleBox, &ScaleBox::setStretchDirection>("stretch-direction"),
};

inline constexpr std::array SafeZoneFields = {
    fieldValue<SafeZone, &SafeZone::setInsets>("insets"),
};

inline constexpr std::array BorderFields = {
    field<Border, &Border::setBorderWidth>("border-width"),
    field<Border, &Border::setBorderColor>("border-color"),
    field<Border, &Border::setCornerRadius>("corner-radius"),
    field<Border, &Border::setBackgroundColor>("background-color"),
    fieldValue<Border, &Border::setPadding>("padding"),
};

inline constexpr std::array ScrollBoxFields = {
    field<ScrollBox, &ScrollBox::setScrollMode>("scroll-mode"),
    fieldValue<ScrollBox, &ScrollBox::setShowScrollbar>("show-scrollbar"),
    field<ScrollBox, &ScrollBox::setScrollbarPosition>("scrollbar-position"),
    fieldValue<ScrollBox, &ScrollBox::setSmoothScroll>("smooth-scroll"),
    field<ScrollBox, &ScrollBox::setScrollStep>("scroll-step"),
};

inline constexpr std::array ListViewFields = {
    FieldSpec{"items", &applyItems},
    fieldValue<ListView, &ListView::setItemTemplate>("item-template"),
    field<ListView, &ListView::setItemHeight>("item-height"),
    field<ListView, &ListView::setEstimatedItemHeight>("estimated-item-height"),
    FieldSpec{"orientation", &applyOrientation},
    field<ListView, &ListView::setSelectionMode>("selection-mode"),
    field<ListView, &ListView::setOverscan>("overscan"),
};

inline constexpr std::array TileViewFields = {
    FieldSpec{"items", &applyItems},
    fieldValue<TileView, &TileView::setItemTemplate>("item-template"),
    field<TileView, &TileView::setTileSize>("tile-size"),
    field<TileView, &TileView::setColumns>("columns"),
    field<TileView, &TileView::setSpacing>("spacing"),
    field<TileView, &TileView::setSelectionMode>("selection-mode"),
};

inline constexpr std::array TreeViewFields = {
    field<TreeView, &TreeView::setNodes>("nodes"),
    field<TreeView, &TreeView::setIndent>("indent"),
    fieldValue<TreeView, &TreeView::setExpandedKeys>("expanded-keys"),
    field<TreeView, &TreeView::setSelectionMode>("selection-mode"),
};

inline constexpr std::array ComboBoxFields = {
    field<ComboBox, &ComboBox::setOptions>("options"),
    fieldValue<ComboBox, &ComboBox::setSelected>("selected"),
    fieldValue<ComboBox, &ComboBox::setPlaceholder>("placeholder"),
    fieldValue<ComboBox, &ComboBox::setSearchable>("searchable"),
    fieldValue<ComboBox, &ComboBox::setMulti>("multi"),
    field<ComboBox, &ComboBox::setMaxVisibleItems>("max-visible-items"),
};

inline constexpr std::array TextViewFields = {
    fieldValue<TextView, &TextView::setText>("text"),
    fieldValue<TextView, &TextView::setTextSource>("text-source"),
    fieldValue<TextView, &TextView::setEncoding>("encoding"),
    fieldValue<TextView, &TextView::setSelectable>("selectable"),
    fieldValue<TextView, &TextView::setCopyable>("copyable"),
    fieldValue<TextView, &TextView::setContextMenu>("context-menu"),
    fieldValue<TextView, &TextView::setWordWrap>("word-wrap"),
    field<TextView, &TextView::setOverflow>("overflow"),
    field<TextView, &TextView::setMaxLines>("max-lines"),
    fieldValue<TextView, &TextView::setVirtualized>("virtualized"),
    field<TextView, &TextView::setOverscanLines>("overscan-lines"),
    field<TextView, &TextView::setChunkSize>("chunk-size"),
    fieldValue<TextView, &TextView::setLazyLoad>("lazy-load"),
    field<TextView, &TextView::setMaxCachedLines>("max-cached-lines"),
    fieldValue<TextView, &TextView::setScrollable>("scrollable"),
    field<TextView, &TextView::setScrollMode>("scroll-mode"),
    fieldValue<TextView, &TextView::setShowScrollbar>("show-scrollbar"),
    field<TextView, &TextView::setScrollbarPosition>("scrollbar-position"),
    fieldValue<TextView, &TextView::setSmoothScroll>("smooth-scroll"),
    fieldValue<TextView, &TextView::setAutoScrollToEnd>("auto-scroll-to-end"),
    field<TextView, &TextView::setScrollStep>("scroll-step"),
    field<TextView, &TextView::setLineHeight>("line-height"),
    field<TextView, &TextView::setParagraphSpacing>("paragraph-spacing"),
    field<TextView, &TextView::setFirstLineIndent>("first-line-indent"),
    field<TextView, &TextView::setTabWidth>("tab-width"),
    fieldValue<TextView, &TextView::setPreserveWhitespace>("preserve-whitespace"),
    field<TextView, &TextView::setHorizontalAlignment>("horizontal-alignment"),
    field<TextView, &TextView::setVerticalAlignment>("vertical-alignment"),
    field<TextView, &TextView::setDirection>("direction"),
    fieldValue<TextView, &TextView::setFont>("font"),
    fieldValue<TextView, &TextView::setRollbackFont>("rollback-font"),
    fieldValue<TextView, &TextView::setFontFamily>("font-family"),
    field<TextView, &TextView::setFontSize>("font-size"),
    field<TextView, &TextView::setFontWeight>("font-weight"),
    field<TextView, &TextView::setFontColor>("font-color"),
    field<TextView, &TextView::setBackgroundColor>("background-color"),
    field<TextView, &TextView::setSelectionColor>("selection-color"),
    fieldValue<TextView, &TextView::setPadding>("padding"),
    fieldValue<TextView, &TextView::setSearchQuery>("search-query"),
    field<TextView, &TextView::setHighlightColor>("highlight-color"),
    fieldValue<TextView, &TextView::setHighlightAll>("highlight-all"),
    field<TextView, &TextView::setCurrentMatchIndex>("current-match-index"),
    fieldValue<TextView, &TextView::setAnchor>("anchor"),
    field<TextView, &TextView::setInitialScrollLine>("initial-scroll-line"),
};

inline constexpr std::array EditorViewFields = {
    fieldValue<EditorView, &EditorView::setDocument>("document"),
    fieldValue<EditorView, &EditorView::setText>("text"),
    fieldValue<EditorView, &EditorView::setEncoding>("encoding"),
    field<EditorView, &EditorView::setLineEnding>("line-ending"),
    fieldValue<EditorView, &EditorView::setReadOnly>("read-only"),
    fieldValue<EditorView, &EditorView::setModified>("modified"),
    fieldValue<EditorView, &EditorView::setAutoSave>("auto-save"),
    field<EditorView, &EditorView::setAutoSaveInterval>("auto-save-interval"),
    field<EditorView, &EditorView::setMaxFileSize>("max-file-size"),
    fieldValue<EditorView, &EditorView::setLargeFileMode>("large-file-mode"),
    fieldValue<EditorView, &EditorView::setVirtualized>("virtualized"),
    field<EditorView, &EditorView::setOverscanLines>("overscan-lines"),
    field<EditorView, &EditorView::setChunkSize>("chunk-size"),
    fieldValue<EditorView, &EditorView::setIncrementalLayout>("incremental-layout"),
    field<EditorView, &EditorView::setMaxUndoStack>("max-undo-stack"),
    field<EditorView, &EditorView::setMaxCachedLines>("max-cached-lines"),
    FieldSpec{"cursor", &applyTextCursor},
    FieldSpec{"selection", &applyTextSelection},
    fieldValue<EditorView, &EditorView::setMultiCursor>("multi-cursor"),
    fieldValue<EditorView, &EditorView::setColumnSelection>("column-selection"),
    fieldValue<EditorView, &EditorView::setSelectAllOnFocus>("select-all-on-focus"),
    fieldValue<EditorView, &EditorView::setCursorBlink>("cursor-blink"),
    field<EditorView, &EditorView::setCursorBlinkInterval>("cursor-blink-interval"),
    field<EditorView, &EditorView::setCursorWidth>("cursor-width"),
    field<EditorView, &EditorView::setCursorColor>("cursor-color"),
    fieldValue<EditorView, &EditorView::setEditable>("editable"),
    fieldValue<EditorView, &EditorView::setInputMethod>("input-method"),
    fieldValue<EditorView, &EditorView::setOverwriteMode>("overwrite-mode"),
    fieldValue<EditorView, &EditorView::setAutoIndent>("auto-indent"),
    field<EditorView, &EditorView::setIndentSize>("indent-size"),
    fieldValue<EditorView, &EditorView::setIndentWithTabs>("indent-with-tabs"),
    field<EditorView, &EditorView::setTabWidth>("tab-width"),
    fieldValue<EditorView, &EditorView::setAutoCloseBrackets>("auto-close-brackets"),
    fieldValue<EditorView, &EditorView::setAutoPairQuotes>("auto-pair-quotes"),
    fieldValue<EditorView, &EditorView::setBracketMatching>("bracket-matching"),
    fieldValue<EditorView, &EditorView::setTrimTrailingWhitespaceOnSave>("trim-trailing-whitespace-on-save"),
    fieldValue<EditorView, &EditorView::setInsertFinalNewline>("insert-final-newline"),
    fieldValue<EditorView, &EditorView::setWordWrap>("word-wrap"),
    field<EditorView, &EditorView::setLineHeight>("line-height"),
    fieldValue<EditorView, &EditorView::setFont>("font"),
    fieldValue<EditorView, &EditorView::setRollbackFont>("rollback-font"),
    fieldValue<EditorView, &EditorView::setFontFamily>("font-family"),
    field<EditorView, &EditorView::setFontSize>("font-size"),
    field<EditorView, &EditorView::setFontWeight>("font-weight"),
    fieldValue<EditorView, &EditorView::setShowLineNumbers>("show-line-numbers"),
    field<EditorView, &EditorView::setLineNumberWidth>("line-number-width"),
    fieldValue<EditorView, &EditorView::setShowGutter>("show-gutter"),
    fieldValue<EditorView, &EditorView::setShowFoldGutter>("show-fold-gutter"),
    fieldValue<EditorView, &EditorView::setShowIndentGuides>("show-indent-guides"),
    fieldValue<EditorView, &EditorView::setShowWhitespace>("show-whitespace"),
    fieldValue<EditorView, &EditorView::setHighlightCurrentLine>("highlight-current-line"),
    field<EditorView, &EditorView::setCurrentLineColor>("current-line-color"),
    field<EditorView, &EditorView::setSelectionColor>("selection-color"),
    field<EditorView, &EditorView::setBackgroundColor>("background-color"),
    field<EditorView, &EditorView::setFontColor>("font-color"),
    fieldValue<EditorView, &EditorView::setPadding>("padding"),
    fieldValue<EditorView, &EditorView::setScrollable>("scrollable"),
    field<EditorView, &EditorView::setScrollMode>("scroll-mode"),
    fieldValue<EditorView, &EditorView::setShowScrollbar>("show-scrollbar"),
    fieldValue<EditorView, &EditorView::setSmoothScroll>("smooth-scroll"),
    field<EditorView, &EditorView::setScrollStep>("scroll-step"),
    fieldValue<EditorView, &EditorView::setLanguage>("language"),
    fieldValue<EditorView, &EditorView::setSyntaxHighlighting>("syntax-highlighting"),
    fieldValue<EditorView, &EditorView::setTheme>("theme"),
    field<EditorView, &EditorView::setHighlightColor>("highlight-color"),
    fieldValue<EditorView, &EditorView::setCodeFolding>("code-folding"),
    field<EditorView, &EditorView::setFoldedRanges>("folded-ranges"),
    fieldValue<EditorView, &EditorView::setAutocomplete>("autocomplete"),
    field<EditorView, &EditorView::setAutocompleteDelay>("autocomplete-delay"),
    field<EditorView, &EditorView::setAutocompleteMaxItems>("autocomplete-max-items"),
    fieldValue<EditorView, &EditorView::setParameterHints>("parameter-hints"),
    fieldValue<EditorView, &EditorView::setDiagnostics>("diagnostics"),
    fieldValue<EditorView, &EditorView::setLspServer>("lsp-server"),
    fieldValue<EditorView, &EditorView::setSearchQuery>("search-query"),
    fieldValue<EditorView, &EditorView::setReplaceQuery>("replace-query"),
    fieldValue<EditorView, &EditorView::setSearchCaseSensitive>("search-case-sensitive"),
    fieldValue<EditorView, &EditorView::setSearchWholeWord>("search-whole-word"),
    fieldValue<EditorView, &EditorView::setSearchRegex>("search-regex"),
    fieldValue<EditorView, &EditorView::setHighlightAll>("highlight-all"),
    field<EditorView, &EditorView::setCurrentMatchIndex>("current-match-index"),
    fieldValue<EditorView, &EditorView::setUndoRedo>("undo-redo"),
    fieldValue<EditorView, &EditorView::setCommandPalette>("command-palette"),
    fieldValue<EditorView, &EditorView::setKeybindings>("keybindings"),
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

// "layout": 16 预设名 → CanvasSlot::applyPreset(只填未显式给出的部分).
std::string applyLayoutPreset(void* Base, infra::SerdeADT const& Value) {
    auto Preset = fromAdt<LayoutPreset>(Value);
    if (!Preset) return Preset.error();
    static_cast<CanvasSlot*>(Base)->applyPreset(*Preset);
    return {};
}

// "align-self": 交叉轴对齐名(缺省随容器; JSON 不含此键即缺省).
std::string applyAlignSelf(void* Base, infra::SerdeADT const& Value) {
    auto Align = fromAdt<ECrossAxisAlignment>(Value);
    if (!Align) return Align.error();
    static_cast<FlexibleSlot*>(Base)->setAlignSelf(*Align);
    return {};
}

// "orientation": 滑块/进度条方向(经动态下行; 冷路径).
std::string applyOrientation(void* Base, infra::SerdeADT const& Value) {
    auto Orientation = fromAdt<EOrientation>(Value);
    if (!Orientation) return Orientation.error();
    bool const Vertical = *Orientation == EOrientation::Vertical;
    if (auto* SliderPtr = dynamic_cast<Slider*>(static_cast<Widget*>(Base))) {
        SliderPtr->setVertical(Vertical);
        return {};
    }
    if (auto* ProgressPtr = dynamic_cast<ProgressBar*>(static_cast<Widget*>(Base))) {
        ProgressPtr->setVertical(Vertical);
        return {};
    }
    return "orientation 不适用于此控件";
}

// "min"/"max" 分键: 与 "range" 复合键同义(规格字段拆分).
std::string applyMin(void* Base, infra::SerdeADT const& Value) {
    auto V = infra::fromAdt<double>(Value);
    if (!V) return V.error();
    float const F = static_cast<float>(*V);
    if (auto* SliderPtr = dynamic_cast<Slider*>(static_cast<Widget*>(Base))) {
        SliderPtr->setMin(F);
        return {};
    }
    if (auto* ProgressPtr = dynamic_cast<ProgressBar*>(static_cast<Widget*>(Base))) {
        ProgressPtr->setMin(F);
        return {};
    }
    return "min 不适用于此控件";
}

std::string applyMax(void* Base, infra::SerdeADT const& Value) {
    auto V = infra::fromAdt<double>(Value);
    if (!V) return V.error();
    float const F = static_cast<float>(*V);
    if (auto* SliderPtr = dynamic_cast<Slider*>(static_cast<Widget*>(Base))) {
        SliderPtr->setMax(F);
        return {};
    }
    if (auto* ProgressPtr = dynamic_cast<ProgressBar*>(static_cast<Widget*>(Base))) {
        ProgressPtr->setMax(F);
        return {};
    }
    return "max 不适用于此控件";
}

// "row-definitions"/"column-definitions": 轨道定义数组.
template<void (Grid::*Setter)(std::vector<GridTrack>)>
std::string applyGridTracks(void* Base, infra::SerdeADT const& Value) {
    auto Tracks = infra::fromAdt<std::vector<GridTrack>>(Value);
    if (!Tracks) return Tracks.error();
    (static_cast<Grid*>(Base)->*Setter)(std::move(*Tracks));
    return {};
}

// "items": 数据项数组(原样拷贝; 运行时数据由 API 注入).
std::string applyItems(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isArray()) return "期望数据项数组";
    std::vector<infra::SerdeADT> Items = Value.asArray();
    if (auto* ListPtr = dynamic_cast<ListView*>(static_cast<Widget*>(Base))) {
        ListPtr->setItems(std::move(Items));
        return {};
    }
    if (auto* TilePtr = dynamic_cast<TileView*>(static_cast<Widget*>(Base))) {
        TilePtr->setItems(std::move(Items));
        return {};
    }
    return "items 不适用于此控件";
}

// "cursor": {line, column} → EditorView::setCursor(列按码点计; 越界夹取).
std::string applyTextCursor(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) return "期望 {line, column} 对象";
    std::expected<double, std::string> Line, Column;
    for (auto const& [Key, Item] : Value.asObject()) {
        if (Key == "line") Line = fromAdt<double>(Item);
        else if (Key == "column") Column = fromAdt<double>(Item);
    }
    if (!Line || !Column) return "cursor 缺少 line/column";
    static_cast<EditorView*>(Base)->setCursor(static_cast<int32_t>(*Line),
                                              static_cast<int32_t>(*Column));
    return {};
}

// "selection": {anchor:{line,column}, active:{line,column}} → EditorView::setSelection.
std::string applyTextSelection(void* Base, infra::SerdeADT const& Value) {
    if (!Value.isObject()) return "期望 {anchor, active} 对象";
    double AnchorLine = 0, AnchorColumn = 0, ActiveLine = 0, ActiveColumn = 0;
    bool HasAnchor = false, HasActive = false;
    for (auto const& [Key, Item] : Value.asObject()) {
        if ((Key != "anchor" && Key != "active") || !Item.isObject()) {
            continue;
        }
        double Line = 0, Column = 0;
        bool HasLine = false, HasColumn = false;
        for (auto const& [Sub, SubItem] : Item.asObject()) {
            auto V = fromAdt<double>(SubItem);
            if (!V) return "selection 端点坐标须为数字";
            if (Sub == "line") { Line = *V; HasLine = true; }
            else if (Sub == "column") { Column = *V; HasColumn = true; }
        }
        if (!HasLine || !HasColumn) return "selection 端点缺少 line/column";
        if (Key == "anchor") { AnchorLine = Line; AnchorColumn = Column; HasAnchor = true; }
        else { ActiveLine = Line; ActiveColumn = Column; HasActive = true; }
    }
    if (!HasAnchor || !HasActive) return "selection 缺少 anchor/active";
    static_cast<EditorView*>(Base)->setSelection(
        static_cast<int32_t>(AnchorLine), static_cast<int32_t>(AnchorColumn),
        static_cast<int32_t>(ActiveLine), static_cast<int32_t>(ActiveColumn));
    return {};
}

// ============================ 插槽字段表 ====================================

inline constexpr std::array LeafSlotFields = {
    fieldValue<LeafSlot, &LeafSlot::setPadding>("padding"),
    field<LeafSlot, &LeafSlot::setHorizontalAlignment>("horizontal-alignment"),
    field<LeafSlot, &LeafSlot::setVerticalAlignment>("vertical-alignment"),
    fieldValue<LeafSlot, &LeafSlot::setLayoutEnabled>("enable-layout"),
};

inline constexpr std::array CanvasSlotFields = {
    field<CanvasSlot, &CanvasSlot::setPosition>("position"),
    field<CanvasSlot, &CanvasSlot::setSize>("size"),
    field<CanvasSlot, &CanvasSlot::setAlignment>("pivot"),
    field<CanvasSlot, &CanvasSlot::setRotation>("rotation"),
    field<CanvasSlot, &CanvasSlot::setZOrder>("zorder"),
    FieldSpec{"anchors", &applyAnchors},
    FieldSpec{"offsets", &applyOffsets},
    FieldSpec{"layout", &applyLayoutPreset},
    fieldValue<PanelSlot, &PanelSlot::setAutoSize>("auto-size"),
};

inline constexpr std::array FlexibleSlotFields = {
    field<FlexibleSlot, &FlexibleSlot::setFlexGrow>("flex-grow"),
    field<FlexibleSlot, &FlexibleSlot::setFlexBasis>("flex-basis"),
    field<FlexibleSlot, &FlexibleSlot::setFlexShrink>("flex-shrink"),
    FieldSpec{"align-self", &applyAlignSelf},
    fieldValue<FlexibleSlot, &FlexibleSlot::setMargin>("margin"),
};

inline constexpr std::array GridSlotFields = {
    field<GridSlot, &GridSlot::setRow>("row"),
    field<GridSlot, &GridSlot::setColumn>("column"),
    field<GridSlot, &GridSlot::setRowSpan>("row-span"),
    field<GridSlot, &GridSlot::setColumnSpan>("column-span"),
};

inline constexpr std::array StackSlotFields = {
    field<StackSlot, &StackSlot::setOffset>("offset"),
    field<StackSlot, &StackSlot::setPivot>("pivot"),
    field<StackSlot, &StackSlot::setZOrder>("zorder"),
};

// ============================ 注册 ==========================================

inline constexpr std::string_view LegacyCanvasAliases[] = {"Canvas"};
inline constexpr std::string_view LegacyFlexBoxAliases[] = {"FlexBox"};
inline constexpr std::string_view LegacyHBoxAliases[] = {"HBox"};
inline constexpr std::string_view LegacyVBoxAliases[] = {"VBox"};
inline constexpr std::string_view LegacyTextAliases[] = {"TextWidget"};
inline constexpr std::string_view LegacyImageAliases[] = {"ImageWidget"};

struct RegisterAllUITypes {
    RegisterAllUITypes() {
        registerWidget<CanvasPanel>("CanvasPanel", CanvasPanelFields, CanvasSlotFields,
                                    "CanvasSlot", LegacyCanvasAliases);
        registerWidget<FlexibleBox>("LinearPanel", FlexibleBoxFields, FlexibleSlotFields,
                                    "FlexibleSlot", LegacyFlexBoxAliases);
        registerWidget<HorizontalBox>("HorizontalBox", FlexibleBoxFields, FlexibleSlotFields,
                                      "FlexibleSlot", LegacyHBoxAliases);
        registerWidget<VerticalBox>("VerticalBox", FlexibleBoxFields, FlexibleSlotFields,
                                    "FlexibleSlot", LegacyVBoxAliases);
        registerWidget<Button>("Button", ButtonFields, LeafSlotFields, "LeafSlot");
        registerWidget<Panel>("Panel", PanelFields, LeafSlotFields, "LeafSlot");
        registerWidget<TextWidget>("TextBlock", TextWidgetFields, LeafSlotFields,
                                   "LeafSlot", LegacyTextAliases);
        registerWidget<ImageWidget>("Image", ImageWidgetFields, LeafSlotFields,
                                    "LeafSlot", LegacyImageAliases);
        registerWidget<Hyperlink>("Hyperlink", HyperlinkFields, LeafSlotFields, "LeafSlot");
        registerWidget<RingLoader>("RingLoader", RingLoaderFields);
        registerWidget<LoadingIndicator>("LoadingIndicator", LoadingIndicatorFields);
        registerWidget<Checkbox>("Checkbox", CheckboxFields);
        registerWidget<RadioButton>("RadioButton", RadioButtonFields);
        registerWidget<Slider>("Slider", SliderFields);
        registerWidget<ProgressBar>("ProgressBar", ProgressBarFields);
        registerWidget<TextInput>("TextInput", TextInputFields);
        registerWidget<Grid>("Grid", GridFields, GridSlotFields, "GridSlot");
        registerWidget<StackPanel>("StackPanel", {}, StackSlotFields, "StackSlot");
        registerWidget<SizeBox>("SizeBox", SizeBoxFields, LeafSlotFields, "LeafSlot");
        registerWidget<ScaleBox>("ScaleBox", ScaleBoxFields, LeafSlotFields, "LeafSlot");
        registerWidget<SafeZone>("SafeZone", SafeZoneFields, LeafSlotFields, "LeafSlot");
        registerWidget<Border>("Border", BorderFields, LeafSlotFields, "LeafSlot");
        registerWidget<ScrollBox>("ScrollBox", ScrollBoxFields, LeafSlotFields, "LeafSlot");
        registerWidget<ListView>("ListView", ListViewFields);
        registerWidget<TileView>("TileView", TileViewFields);
        registerWidget<TreeView>("TreeView", TreeViewFields);
        registerWidget<ComboBox>("ComboBox", ComboBoxFields);
        registerWidget<TextView>("TextView", TextViewFields);
        registerWidget<EditorView>("EditorView", EditorViewFields);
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
