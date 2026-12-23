// TextView.hpp — 只读长文本视图(规格 TextView): 整段文本排版 + 滚动.
//
// 实现要点(M5 里程碑):
//   * 整段文本经单个 TextLayoutEngine 排版(word-wrap 时最大行宽 = 视口宽);
//     滚动只做平移变换 —— 排版仅在文本/字体/视口宽变化时重建, 滚动热路径
//     零分配;
//   * 垂直/水平滚动自绘滚动条(参照 ScrollBox 模式), 滚轮链式冒泡(未到底
//     放行给外层);
//   * 选择/复制为描述级简化: selectable/copyable 存储 + describe() 上报,
//     不绘制真实选区;
//   * 查找高亮为简单行扫描: 按 '\n' 切行, 命中行整行叠加 highlight-color;
//     行高 = 排版引擎自然行高(line-height 字段先存储, 引擎支持后接入);
//   * 虚拟化/惰性加载/chunk 等字段先存储(text-source 未实现文件加载),
//     后续里程碑接入(各 setter 注释标注).
//
// 与 TextBlock 的区别: TextBlock 面向短文本; 本控件面向大段/长文档文本.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/TextLayoutEngine.hpp>
#include <caelum/widgets/ScrollBox.hpp>
#include <caelum/widgets/Widget.hpp>

#include <memory>
#include <string>
#include <vector>

namespace caelum::ui {

// 文本方向(规格 TextDirection).
enum class ETextDirection : uint8_t {
    Ltr,
    Rtl,
};

// 溢出模式(规格 Overflow 子集).
enum class EOverflowMode : uint8_t {
    Clip,
    Ellipsis,
    Scroll,
};

// 水平对齐(规格 HAlign 子集, 含 Justify).
enum class ETextHAlign : uint8_t {
    Start,
    Center,
    End,
    Justify,   // 两端对齐: 先存储, 排版引擎接入后生效
};

// 垂直对齐(规格 VAlign 子集).
enum class ETextVAlign : uint8_t {
    Top,
    Center,
    Bottom,
};

class PICTOR_CORE_API TextView : public LeafWidget
{
public:
    TextView();

    // ---- 文本来源 ----
    void setText(std::string Value);
    [[nodiscard]] std::string const& text() const noexcept { return Text; }
    // 长文本资源路径/URL(按需加载未实现: 先存储, 后续里程碑接入).
    void setTextSource(std::string Value) noexcept { TextSource = std::move(Value); SourceTried = false; }
    [[nodiscard]] std::string const& textSource() const noexcept { return TextSource; }
    // 文本编码(text-source 加载时使用; 先存储).
    void setEncoding(std::string Value) noexcept { Encoding = std::move(Value); }
    [[nodiscard]] std::string const& encoding() const noexcept { return Encoding; }

    // ---- 只读展示语义 ----
    void setSelectable(bool Value);
    [[nodiscard]] bool isSelectable() const noexcept { return Selectable; }
    void setCopyable(bool Value) noexcept { Copyable = Value; }
    [[nodiscard]] bool isCopyable() const noexcept { return Copyable; }
    // 右键菜单(复制/全选等; 先存储, 菜单宿主后续接入).
    void setContextMenu(bool Value) noexcept { ContextMenu = Value; }
    [[nodiscard]] bool isContextMenu() const noexcept { return ContextMenu; }

    // ---- 换行与溢出 ----
    void setWordWrap(bool Value);
    [[nodiscard]] bool wordWrap() const noexcept { return WordWrap; }
    void setOverflow(EOverflowMode Value);
    [[nodiscard]] EOverflowMode overflow() const noexcept { return Overflow; }
    // 最大显示行数; 0 = 不限(超出按行高截断显示).
    void setMaxLines(int32_t Value);
    [[nodiscard]] int32_t maxLines() const noexcept { return MaxLines; }

    // ---- 长文本虚拟化/性能(先存储; 排版整体重建已由引擎惰性化) ----
    void setVirtualized(bool Value) noexcept { Virtualized = Value; }
    [[nodiscard]] bool isVirtualized() const noexcept { return Virtualized; }
    void setOverscanLines(int32_t Value) noexcept { OverscanLines = Value; }
    [[nodiscard]] int32_t overscanLines() const noexcept { return OverscanLines; }
    void setChunkSize(int32_t Value) noexcept { ChunkSize = Value; }
    [[nodiscard]] int32_t chunkSize() const noexcept { return ChunkSize; }
    void setLazyLoad(bool Value) noexcept { LazyLoad = Value; }
    [[nodiscard]] bool isLazyLoad() const noexcept { return LazyLoad; }
    void setMaxCachedLines(int32_t Value) noexcept { MaxCachedLines = Value; }
    [[nodiscard]] int32_t maxCachedLines() const noexcept { return MaxCachedLines; }

    // ---- 滚动 ----
    void setScrollable(bool Value) noexcept { Scrollable = Value; }
    [[nodiscard]] bool isScrollable() const noexcept { return Scrollable; }
    void setScrollMode(EScrollMode Value);
    [[nodiscard]] EScrollMode scrollMode() const noexcept { return ScrollMode; }
    void setShowScrollbar(bool Value);
    [[nodiscard]] bool isShowScrollbar() const noexcept { return ShowScrollbar; }
    void setScrollbarPosition(EScrollbarPosition Value);
    [[nodiscard]] EScrollbarPosition scrollbarPosition() const noexcept { return ScrollbarPosition; }
    void setSmoothScroll(bool Value) noexcept { SmoothScroll = Value; }
    [[nodiscard]] bool isSmoothScroll() const noexcept { return SmoothScroll; }
    void setAutoScrollToEnd(bool Value) noexcept { AutoScrollToEnd = Value; }
    [[nodiscard]] bool isAutoScrollToEnd() const noexcept { return AutoScrollToEnd; }
    void setScrollStep(float Value);
    [[nodiscard]] float scrollStep() const noexcept { return ScrollStep; }

    // 滚动偏移(px; 正值 = 内容向下/向右; 越界夹取).
    void setScrollOffset(Vec2f Value);
    [[nodiscard]] Vec2f scrollOffset() const noexcept { return ScrollOffset; }
    void scrollTo(Vec2f Value);
    void scrollToTop() { scrollTo({0, 0}); }
    void scrollToBottom();

    // ---- 段落与行排版 ----
    // 行高倍数/段落间距/首行缩进(先存储; 排版引擎按能力逐步接入).
    void setLineHeight(float Value) noexcept { LineHeight = Value; }
    [[nodiscard]] float lineHeight() const noexcept { return LineHeight; }
    void setParagraphSpacing(float Value) noexcept { ParagraphSpacing = Value; }
    [[nodiscard]] float paragraphSpacing() const noexcept { return ParagraphSpacing; }
    void setFirstLineIndent(float Value) noexcept { FirstLineIndent = Value; }
    [[nodiscard]] float firstLineIndent() const noexcept { return FirstLineIndent; }
    void setTabWidth(int32_t Value) noexcept { TabWidth = Value; }
    [[nodiscard]] int32_t tabWidth() const noexcept { return TabWidth; }
    void setPreserveWhitespace(bool Value) noexcept { PreserveWhitespace = Value; }
    [[nodiscard]] bool isPreserveWhitespace() const noexcept { return PreserveWhitespace; }
    void setHorizontalAlignment(ETextHAlign Value);
    [[nodiscard]] ETextHAlign horizontalAlignment() const noexcept { return HAlign; }
    void setVerticalAlignment(ETextVAlign Value);
    [[nodiscard]] ETextVAlign verticalAlignment() const noexcept { return VAlign; }
    // 文本方向(先存储; bidi 完整支持后生效).
    void setDirection(ETextDirection Value) noexcept { Direction = Value; }
    [[nodiscard]] ETextDirection direction() const noexcept { return Direction; }

    // ---- 字体 ----
    void setFont(std::string Value);
    [[nodiscard]] std::string const& font() const noexcept { return Font; }
    void setRollbackFont(std::string Value) noexcept { RollbackFont = std::move(Value); }
    [[nodiscard]] std::string const& rollbackFont() const noexcept { return RollbackFont; }
    void setFontFamily(std::vector<std::string> Value) { FontFamily = std::move(Value); }
    [[nodiscard]] std::vector<std::string> const& fontFamily() const noexcept { return FontFamily; }
    void setFontSize(float Value);
    [[nodiscard]] float fontSize() const noexcept { return FontSize; }
    void setFontWeight(float Value);
    [[nodiscard]] float fontWeight() const noexcept { return FontWeight; }
    void setFontColor(Color Value);
    [[nodiscard]] Color fontColor() const noexcept { return FontColor; }

    // ---- 颜色与内边距 ----
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return BackgroundColor; }
    void setSelectionColor(Color Value) noexcept { SelectionColor = Value; }
    [[nodiscard]] Color selectionColor() const noexcept { return SelectionColor; }
    void setPadding(Padding Value);
    [[nodiscard]] Padding padding() const noexcept { return PaddingValue; }

    // ---- 查找与高亮 ----
    void setSearchQuery(std::string Value);
    [[nodiscard]] std::string const& searchQuery() const noexcept { return SearchQuery; }
    void setHighlightColor(Color Value) noexcept { HighlightColor = Value; }
    [[nodiscard]] Color highlightColor() const noexcept { return HighlightColor; }
    void setHighlightAll(bool Value);
    [[nodiscard]] bool isHighlightAll() const noexcept { return HighlightAll; }
    void setCurrentMatchIndex(int32_t Value);
    [[nodiscard]] int32_t currentMatchIndex() const noexcept { return CurrentMatchIndex; }
    // 命中行总数(简单行扫描结果).
    [[nodiscard]] size_t matchCount() const;

    // ---- 锚点/定位 ----
    void setAnchor(std::string Value) noexcept { Anchor = std::move(Value); }
    [[nodiscard]] std::string const& anchor() const noexcept { return Anchor; }
    // 初始滚动行(首次排布时应用一次).
    void setInitialScrollLine(int32_t Value) noexcept { InitialScrollLine = Value; }
    [[nodiscard]] int32_t initialScrollLine() const noexcept { return InitialScrollLine; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    [[nodiscard]] ECursorShape cursorShape() const noexcept override
    {
        return Selectable ? ECursorShape::IBeam : ECursorShape::Arrow;
    }
    [[nodiscard]] bool paintsFocusRing() const noexcept override { return true; }
    void describe(AccessibilityNode& Node) const override;
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    void onInvalidateTextures() override;

private:
    // 排版引擎自然行高(引擎按字体/字号自行决定; 供滚动几何与行扫描对齐).
    [[nodiscard]] float naturalLineHeight() const;
    // 查找命中行(简单行扫描; 结果按 (SearchQuery, Text) 版本缓存).
    [[nodiscard]] std::vector<size_t> const& matchLines() const;
    // 应用滚动(返回是否仍在范围内; 未到底返回 true 供滚轮链式冒泡).
    [[nodiscard]] bool applyScroll(float Dx, float Dy);
    // 当前可滚动范围(内容尺寸 - 视口).
    [[nodiscard]] Vec2f scrollRange() const;
    // 内容尺寸(含 wrap 宽度约束下的测量; onArrange 时缓存).
    [[nodiscard]] Vec2f contentSize() const;

    std::unique_ptr<TextLayoutEngine> Engine;
    std::unique_ptr<TextLayoutEngine> ProbeEngine;   // 自然行高探测(冷路径)

    std::string Text;
    // 惰性加载 text-source(首次绘制/测量前; 冷路径一次).
    void ensureDocumentLoaded();

    std::string TextSource;
    std::string Encoding{"utf-8"};
    bool SourceTried{false};
    std::string Font;
    std::string RollbackFont;
    std::vector<std::string> FontFamily;
    std::string SearchQuery;
    std::string Anchor;

    bool Selectable{true};
    bool Copyable{true};
    bool ContextMenu{true};
    bool WordWrap{true};
    bool Virtualized{true};
    bool LazyLoad{true};
    bool Scrollable{true};
    bool ShowScrollbar{true};
    bool SmoothScroll{true};
    bool AutoScrollToEnd{false};
    bool PreserveWhitespace{false};
    bool HighlightAll{true};

    EOverflowMode Overflow{EOverflowMode::Scroll};
    EScrollMode ScrollMode{EScrollMode::Vertical};
    EScrollbarPosition ScrollbarPosition{EScrollbarPosition::Right};
    ETextDirection Direction{ETextDirection::Ltr};
    ETextHAlign HAlign{ETextHAlign::Start};
    ETextVAlign VAlign{ETextVAlign::Top};

    int32_t MaxLines{0};
    int32_t OverscanLines{16};
    int32_t ChunkSize{4096};
    int32_t MaxCachedLines{2048};
    int32_t TabWidth{4};
    int32_t CurrentMatchIndex{-1};
    int32_t InitialScrollLine{0};

    float LineHeight{1.5f};
    float ParagraphSpacing{8.0f};
    float FirstLineIndent{0.0f};
    float ScrollStep{48.0f};
    float FontSize{16.0f};
    float FontWeight{400.0f};
    float ScrollbarThickness{10.0f};

    Color FontColor{0.0f, 0.0f, 0.0f, 1.0f};
    Color BackgroundColor{0.0f, 0.0f, 0.0f, 0.0f};
    Color SelectionColor{0.25f, 0.5f, 1.0f, 0.5f};
    Color HighlightColor{1.0f, 0.86f, 0.0f, 0.63f};

    Padding PaddingValue{};

    Vec2f ScrollOffset{};
    mutable Vec2f CachedContent{};
    bool InitialScrollApplied{false};
    bool AutoScrollPending{false};
    bool ReadyFired{false};

    // 查找命中行缓存(SearchQuery/Text 变化置脏; 稳态零分配).
    mutable std::vector<size_t> MatchLineCache;
    mutable bool MatchDirty{true};
    // 自然行高缓存(字号变化置脏).
    mutable float NaturalLineHeight{0.0f};
    mutable float NaturalLineHeightFontSize{0.0f};
};

} // namespace caelum::ui
