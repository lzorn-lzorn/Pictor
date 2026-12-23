// EditorView.hpp — 可编辑代码编辑器(规格 EditorView): 行数组 + 字节光标 +
// 撤销栈 + 虚拟化行渲染.
//
// 实现要点(M5 里程碑):
//   * 文档 = 按 '\n' 切分的行数组(std::vector<std::string>); 光标为
//     (行, 行内字节偏移), 移动/删除经 infra::unicode::decodeCheckedUtf8
//     码点感知(多字节字符整体移动/删除);
//   * 渲染: 整段文本(行间 '\n' 连接)经单个 TextLayoutEngine 排版, 滚动 =
//     平移变换 —— 排版仅在文本/字体/视口宽变化时重建, 滚动热路径零分配;
//     行号栏/当前行高亮/选区/查找命中/光标按"自然行高"几何叠加;
//   * 实现 ITextInputHandler: 文本插入(IME 简化直插)与 wantsKeyForText
//     (编辑器声明吃掉 Tab, Tab 不参与焦点导航);
//   * 键盘编辑: 方向/Home/End/PageUp/Down/退格/删除/回车(自动缩进)/
//     Tab 缩进(Shift+Tab 反缩进)/Ctrl+Z|Y 撤销重做/Ctrl+A 全选/Ctrl+C
//     复制事件/Ctrl+S 保存事件;
//   * 语法高亮: language/theme 存储 + 单色简化渲染; ILanguageTokenizer
//     注册表(语言 id → 行注释级分词)在本文件定义, Plaintext/Json/Cpp
//     内置实现 —— 逐 token 着色留待后续里程碑;
//   * 未接行为字段(autocomplete/diagnostics/lsp/code-folding/keybindings
//     等)全部存储, 各 setter 注释标注.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/TextLayoutEngine.hpp>
#include <caelum/widgets/ScrollBox.hpp>
#include <caelum/widgets/Widget.hpp>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace caelum::ui {

// 行尾(规格 LineEnding; 先存储, 保存时按声明转换).
enum class ELineEnding : uint8_t {
    Lf,
    Crlf,
    Cr,
    Auto,   // 按检测结果
};

// 折叠区域(规格 folded-ranges 元素; 先存储, 折叠渲染后续接入).
struct EditorFoldedRange
{
    int32_t StartLine{0};
    int32_t EndLine{0};

    friend constexpr bool operator==(EditorFoldedRange const&, EditorFoldedRange const&) noexcept = default;
};

// ---- 语言分词(接口先行; 行注释级实现, 逐 token 着色后续里程碑) ----

/**
 * @brief 语言分词器: 语言 id(注册表键, 内置值 PascalCase)→ 行级简单分词.
 * @note 当前仅提供行注释定位与关键字集合; 完整 token 流后续里程碑接入.
 */
class ILanguageTokenizer
{
public:
    virtual ~ILanguageTokenizer() = default;

    /**
     * @brief 行注释起始字节偏移; 无行注释返回 npos.
     * @param Line 单行文本(不含换行符)
     */
    virtual size_t lineCommentOffset(std::string_view Line) const = 0;

    /**
     * @brief 关键字集合(命中即着色; 空 = 无关键字着色).
     */
    virtual std::span<std::string_view const> keywords() const = 0;
};

/**
 * @brief 语言分词注册表: 语言 id → 分词器(生命周期由注册表持有).
 * @note 内置 Plaintext/Json/Cpp 于 EditorView.cpp 静态初始化期注册;
 *       自定义语言在运行时 add 注册(主线程).
 */
class PICTOR_CORE_API LanguageTokenizerRegistry
{
public:
    static LanguageTokenizerRegistry& instance() noexcept;

    LanguageTokenizerRegistry(LanguageTokenizerRegistry const&) = delete;
    LanguageTokenizerRegistry& operator=(LanguageTokenizerRegistry const&) = delete;

    /// @brief 注册/覆盖语言分词器(同名覆盖).
    void add(std::string_view Language, std::unique_ptr<ILanguageTokenizer> Tokenizer);

    /// @brief 查找语言分词器; 未命中返回 nullptr.
    [[nodiscard]] ILanguageTokenizer const* find(std::string_view Language) const noexcept;

    [[nodiscard]] size_t count() const noexcept { return Tokenizers.size(); }

private:
    LanguageTokenizerRegistry() = default;

    std::unordered_map<std::string, std::unique_ptr<ILanguageTokenizer>> Tokenizers;
};

class PICTOR_CORE_API EditorView : public LeafWidget, public ITextInputHandler
{
public:
    EditorView();

    // ---- 文档来源与保存 ----
    // 文档资源路径/URI(文件加载未实现: 先存储, 后续里程碑接入).
    void setDocument(std::string Value) noexcept { Document = std::move(Value); DocumentTried = false; }
    [[nodiscard]] std::string const& document() const noexcept { return Document; }
    // 整段文本(行切分 + 光标复位 + 撤销栈清空).
    void setText(std::string Value);
    [[nodiscard]] std::string text() const;
    void setEncoding(std::string Value) noexcept { Encoding = std::move(Value); }
    [[nodiscard]] std::string const& encoding() const noexcept { return Encoding; }
    void setLineEnding(ELineEnding Value) noexcept { LineEnding = Value; }
    [[nodiscard]] ELineEnding lineEnding() const noexcept { return LineEnding; }
    // 只读: 禁止编辑但可浏览/选择.
    void setReadOnly(bool Value);
    [[nodiscard]] bool isReadOnly() const noexcept { return ReadOnly; }
    void setModified(bool Value);
    [[nodiscard]] bool isModified() const noexcept { return Modified; }
    void setAutoSave(bool Value) noexcept { AutoSave = Value; }
    [[nodiscard]] bool isAutoSave() const noexcept { return AutoSave; }
    // 自动保存间隔(秒; 计时驱动后续接入, 先存储).
    void setAutoSaveInterval(float Value) noexcept { AutoSaveInterval = Value; }
    [[nodiscard]] float autoSaveInterval() const noexcept { return AutoSaveInterval; }
    // 最大可打开文件大小(字节; 文件加载未实现, 先存储).
    void setMaxFileSize(int64_t Value) noexcept { MaxFileSize = Value; }
    [[nodiscard]] int64_t maxFileSize() const noexcept { return MaxFileSize; }
    void setLargeFileMode(bool Value) noexcept { LargeFileMode = Value; }
    [[nodiscard]] bool isLargeFileMode() const noexcept { return LargeFileMode; }

    // ---- 编辑缓冲与性能 ----
    // 虚拟化/overscan/chunk 等(渲染整体经引擎惰性化, 字段先存储).
    void setVirtualized(bool Value) noexcept { Virtualized = Value; }
    [[nodiscard]] bool isVirtualized() const noexcept { return Virtualized; }
    void setOverscanLines(int32_t Value) noexcept { OverscanLines = Value; }
    [[nodiscard]] int32_t overscanLines() const noexcept { return OverscanLines; }
    void setChunkSize(int32_t Value) noexcept { ChunkSize = Value; }
    [[nodiscard]] int32_t chunkSize() const noexcept { return ChunkSize; }
    void setIncrementalLayout(bool Value) noexcept { IncrementalLayout = Value; }
    [[nodiscard]] bool isIncrementalLayout() const noexcept { return IncrementalLayout; }
    void setMaxUndoStack(int32_t Value);
    [[nodiscard]] int32_t maxUndoStack() const noexcept { return MaxUndoStack; }
    void setMaxCachedLines(int32_t Value) noexcept { MaxCachedLines = Value; }
    [[nodiscard]] int32_t maxCachedLines() const noexcept { return MaxCachedLines; }

    // ---- 光标与选区 ----
    // 光标位置(Line 0-based; Column 按码点计; 越界夹取).
    void setCursor(int32_t Line, int32_t Column);
    [[nodiscard]] size_t cursorLine() const noexcept { return CursorLine; }
    [[nodiscard]] size_t cursorColumnBytes() const noexcept { return CursorColumn; }
    // 选区 {anchor, active}(坐标规则同上; 自动归一化为 anchor ≤ active).
    void setSelection(int32_t AnchorLine, int32_t AnchorColumn,
                      int32_t ActiveLine, int32_t ActiveColumn);
    [[nodiscard]] bool hasSelection() const noexcept { return SelectionActive; }
    [[nodiscard]] std::string selectedText() const;
    void setMultiCursor(bool Value) noexcept { MultiCursor = Value; }
    [[nodiscard]] bool isMultiCursor() const noexcept { return MultiCursor; }
    void setColumnSelection(bool Value) noexcept { ColumnSelection = Value; }
    [[nodiscard]] bool isColumnSelection() const noexcept { return ColumnSelection; }
    void setSelectAllOnFocus(bool Value) noexcept { SelectAllOnFocus = Value; }
    [[nodiscard]] bool isSelectAllOnFocus() const noexcept { return SelectAllOnFocus; }
    void setCursorBlink(bool Value) noexcept { CursorBlink = Value; }
    [[nodiscard]] bool isCursorBlink() const noexcept { return CursorBlink; }
    // 闪烁周期(秒; 无 tick 驱动源, 当前静态绘制, 先存储).
    void setCursorBlinkInterval(float Value) noexcept { CursorBlinkInterval = Value; }
    [[nodiscard]] float cursorBlinkInterval() const noexcept { return CursorBlinkInterval; }
    void setCursorWidth(float Value);
    [[nodiscard]] float cursorWidth() const noexcept { return CursorWidth; }
    void setCursorColor(Color Value);
    [[nodiscard]] Color cursorColor() const noexcept { return CursorColor; }

    // ---- 输入与编辑行为 ----
    void setEditable(bool Value);
    [[nodiscard]] bool isEditable() const noexcept { return Editable; }
    void setInputMethod(bool Value) noexcept { InputMethod = Value; }
    [[nodiscard]] bool isInputMethod() const noexcept { return InputMethod; }
    // 覆盖模式(先存储; 插入模式为主, 覆盖接入后生效).
    void setOverwriteMode(bool Value) noexcept { OverwriteMode = Value; }
    [[nodiscard]] bool isOverwriteMode() const noexcept { return OverwriteMode; }
    void setAutoIndent(bool Value) noexcept { AutoIndent = Value; }
    [[nodiscard]] bool isAutoIndent() const noexcept { return AutoIndent; }
    void setIndentSize(int32_t Value);
    [[nodiscard]] int32_t indentSize() const noexcept { return IndentSize; }
    void setIndentWithTabs(bool Value) noexcept { IndentWithTabs = Value; }
    [[nodiscard]] bool isIndentWithTabs() const noexcept { return IndentWithTabs; }
    void setTabWidth(int32_t Value) noexcept { TabWidth = Value; }
    [[nodiscard]] int32_t tabWidth() const noexcept { return TabWidth; }
    // 自动闭合括号/引号(插入开括号与引号时成对补全).
    void setAutoCloseBrackets(bool Value) noexcept { AutoCloseBrackets = Value; }
    [[nodiscard]] bool isAutoCloseBrackets() const noexcept { return AutoCloseBrackets; }
    void setAutoPairQuotes(bool Value) noexcept { AutoPairQuotes = Value; }
    [[nodiscard]] bool isAutoPairQuotes() const noexcept { return AutoPairQuotes; }
    void setBracketMatching(bool Value) noexcept { BracketMatching = Value; }
    [[nodiscard]] bool isBracketMatching() const noexcept { return BracketMatching; }
    void setTrimTrailingWhitespaceOnSave(bool Value) noexcept { TrimTrailingWhitespaceOnSave = Value; }
    [[nodiscard]] bool isTrimTrailingWhitespaceOnSave() const noexcept { return TrimTrailingWhitespaceOnSave; }
    void setInsertFinalNewline(bool Value) noexcept { InsertFinalNewline = Value; }
    [[nodiscard]] bool isInsertFinalNewline() const noexcept { return InsertFinalNewline; }
    void setWordWrap(bool Value);
    [[nodiscard]] bool wordWrap() const noexcept { return WordWrap; }
    void setLineHeight(float Value) noexcept { LineHeight = Value; }
    [[nodiscard]] float lineHeight() const noexcept { return LineHeight; }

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

    // ---- 行号与边栏 ----
    void setShowLineNumbers(bool Value);
    [[nodiscard]] bool isShowLineNumbers() const noexcept { return ShowLineNumbers; }
    // 行号栏宽度(px); 0 = 按最大行号位数自动.
    void setLineNumberWidth(float Value) noexcept { LineNumberWidth = Value; }
    [[nodiscard]] float lineNumberWidth() const noexcept { return LineNumberWidth; }
    void setShowGutter(bool Value);
    [[nodiscard]] bool isShowGutter() const noexcept { return ShowGutter; }
    void setShowFoldGutter(bool Value) noexcept { ShowFoldGutter = Value; }
    [[nodiscard]] bool isShowFoldGutter() const noexcept { return ShowFoldGutter; }
    void setShowIndentGuides(bool Value) noexcept { ShowIndentGuides = Value; }
    [[nodiscard]] bool isShowIndentGuides() const noexcept { return ShowIndentGuides; }
    void setShowWhitespace(bool Value) noexcept { ShowWhitespace = Value; }
    [[nodiscard]] bool isShowWhitespace() const noexcept { return ShowWhitespace; }
    void setHighlightCurrentLine(bool Value);
    [[nodiscard]] bool isHighlightCurrentLine() const noexcept { return HighlightCurrentLine; }
    void setCurrentLineColor(Color Value) noexcept { CurrentLineColor = Value; }
    [[nodiscard]] Color currentLineColor() const noexcept { return CurrentLineColor; }
    void setSelectionColor(Color Value) noexcept { SelectionColor = Value; }
    [[nodiscard]] Color selectionColor() const noexcept { return SelectionColor; }
    void setBackgroundColor(Color Value);
    [[nodiscard]] Color backgroundColor() const noexcept { return BackgroundColor; }
    void setFontColor(Color Value);
    [[nodiscard]] Color fontColor() const noexcept { return FontColor; }
    void setPadding(Padding Value);
    [[nodiscard]] Padding padding() const noexcept { return PaddingValue; }

    // ---- 滚动 ----
    void setScrollable(bool Value) noexcept { Scrollable = Value; }
    [[nodiscard]] bool isScrollable() const noexcept { return Scrollable; }
    void setScrollMode(EScrollMode Value);
    [[nodiscard]] EScrollMode scrollMode() const noexcept { return ScrollMode; }
    void setShowScrollbar(bool Value);
    [[nodiscard]] bool isShowScrollbar() const noexcept { return ShowScrollbar; }
    void setSmoothScroll(bool Value) noexcept { SmoothScroll = Value; }
    [[nodiscard]] bool isSmoothScroll() const noexcept { return SmoothScroll; }
    void setScrollStep(float Value);
    [[nodiscard]] float scrollStep() const noexcept { return ScrollStep; }
    void setScrollOffset(Vec2f Value);
    [[nodiscard]] Vec2f scrollOffset() const noexcept { return {ScrollX, ScrollOffset}; }
    void scrollTo(Vec2f Value);
    // 光标滚入视口(编辑/移动后调用).
    void scrollToCursor();

    // ---- 语法高亮与语言服务 ----
    // 语言 ID(注册表键, 内置值 PascalCase: Plaintext/Json/Cpp/...).
    void setLanguage(std::string Value);
    [[nodiscard]] std::string const& language() const noexcept { return Language; }
    void setSyntaxHighlighting(bool Value) noexcept { SyntaxHighlighting = Value; }
    [[nodiscard]] bool isSyntaxHighlighting() const noexcept { return SyntaxHighlighting; }
    void setTheme(std::string Value) noexcept { Theme = std::move(Value); }
    [[nodiscard]] std::string const& theme() const noexcept { return Theme; }
    void setHighlightColor(Color Value) noexcept { HighlightColor = Value; }
    [[nodiscard]] Color highlightColor() const noexcept { return HighlightColor; }
    void setCodeFolding(bool Value) noexcept { CodeFolding = Value; }
    [[nodiscard]] bool isCodeFolding() const noexcept { return CodeFolding; }
    void setFoldedRanges(std::vector<EditorFoldedRange> Value);
    [[nodiscard]] std::vector<EditorFoldedRange> const& foldedRanges() const noexcept { return FoldedRanges; }
    // autocomplete/parameter-hints/diagnostics/lsp(语言服务后续里程碑接入,
    // 字段先存储).
    void setAutocomplete(bool Value) noexcept { Autocomplete = Value; }
    [[nodiscard]] bool isAutocomplete() const noexcept { return Autocomplete; }
    void setAutocompleteDelay(int32_t Value) noexcept { AutocompleteDelay = Value; }
    [[nodiscard]] int32_t autocompleteDelay() const noexcept { return AutocompleteDelay; }
    void setAutocompleteMaxItems(int32_t Value) noexcept { AutocompleteMaxItems = Value; }
    [[nodiscard]] int32_t autocompleteMaxItems() const noexcept { return AutocompleteMaxItems; }
    void setParameterHints(bool Value) noexcept { ParameterHints = Value; }
    [[nodiscard]] bool isParameterHints() const noexcept { return ParameterHints; }
    void setDiagnostics(bool Value) noexcept { Diagnostics = Value; }
    [[nodiscard]] bool isDiagnostics() const noexcept { return Diagnostics; }
    void setLspServer(std::string Value) noexcept { LspServer = std::move(Value); }
    [[nodiscard]] std::string const& lspServer() const noexcept { return LspServer; }

    // ---- 查找与替换 ----
    void setSearchQuery(std::string Value);
    [[nodiscard]] std::string const& searchQuery() const noexcept { return SearchQuery; }
    void setReplaceQuery(std::string Value) noexcept { ReplaceQuery = std::move(Value); }
    [[nodiscard]] std::string const& replaceQuery() const noexcept { return ReplaceQuery; }
    void setSearchCaseSensitive(bool Value);
    [[nodiscard]] bool isSearchCaseSensitive() const noexcept { return SearchCaseSensitive; }
    void setSearchWholeWord(bool Value);
    [[nodiscard]] bool isSearchWholeWord() const noexcept { return SearchWholeWord; }
    // 正则查找(先存储; 正则引擎后续接入, 当前按字面量匹配).
    void setSearchRegex(bool Value) noexcept { SearchRegex = Value; }
    [[nodiscard]] bool isSearchRegex() const noexcept { return SearchRegex; }
    void setHighlightAll(bool Value);
    [[nodiscard]] bool isHighlightAll() const noexcept { return HighlightAll; }
    void setCurrentMatchIndex(int32_t Value);
    [[nodiscard]] int32_t currentMatchIndex() const noexcept { return CurrentMatchIndex; }
    // 命中行总数(简单行扫描结果).
    [[nodiscard]] size_t matchCount() const;

    // ---- 撤销/重做与命令 ----
    void setUndoRedo(bool Value) noexcept { UndoRedoEnabled = Value; }
    [[nodiscard]] bool isUndoRedo() const noexcept { return UndoRedoEnabled; }
    void setCommandPalette(bool Value) noexcept { CommandPalette = Value; }
    [[nodiscard]] bool isCommandPalette() const noexcept { return CommandPalette; }
    // 键位方案 ID(Default/Vim/Emacs/自定义注册名; Vim/Emacs 键映射后续接入).
    void setKeybindings(std::string Value) noexcept { Keybindings = std::move(Value); }
    [[nodiscard]] std::string const& keybindings() const noexcept { return Keybindings; }
    void undo();
    void redo();
    [[nodiscard]] bool canUndo() const noexcept { return !UndoStack.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !RedoStack.empty(); }

    // ---- 编辑 API(代码驱动) ----
    void insertText(std::string_view Text, bool BypassAutoPair = false);
    // 删除 [Start, End) 行/列区间并收敛光标(IME 组合替换等).
    void deleteRange(size_t StartLine, size_t StartColumn, size_t EndLine, size_t EndColumn);
    // document 路径惰性加载(首次绘制前; 一次).
    void ensureDocumentLoaded();
    // 保存到 document 路径(自动保存/on-save 共用).
    bool saveDocument();
    // 自动保存 tick(modified && auto-save).
    [[nodiscard]] bool wantsTick() const noexcept override { return AutoSave && Modified; }
    void onTick(float DeltaSeconds) override;
    void selectAll();
    void clearSelection() noexcept;

    // ---- ITextInputHandler ----
    void handleTextEvent(UITextEvent const& Event) override;
    [[nodiscard]] bool wantsKeyForText(UIKeyEvent const&) const override { return true; }
    // Dispatcher 经本钩子发现文本处理器(基类默认 nullptr).
    [[nodiscard]] ITextInputHandler* asTextInputHandler() noexcept override { return this; }

    // ---- 行访问(宿主/测试用) ----
    [[nodiscard]] size_t lineCount() const noexcept { return Lines.size(); }
    [[nodiscard]] std::string const& line(size_t Index) const;

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    [[nodiscard]] ECursorShape cursorShape() const noexcept override { return ECursorShape::IBeam; }
    [[nodiscard]] bool paintsFocusRing() const noexcept override { return true; }
    void describe(AccessibilityNode& Node) const override;
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeydown(UIKeyEvent const& Event) override;
    void onFocusGained() override;
    void onFocusLost() override;
    void onInvalidateTextures() override;

private:
    // ---- 文档原语 ----
    // 整段文本 → 行数组(保留空行; 剥离行尾 '\r').
    void replaceLinesFromText(std::string const& Text);
    // 行数组 → 整段文本('\n' 连接).
    [[nodiscard]] std::string joinLines() const;
    // 行同步进内容引擎(脏标驱动; 编辑冷路径).
    void syncEngineText() const;

    // ---- 编辑原语 ----
    void pushUndoSnapshot();
    void notifyEdited();
    void notifyCursorMoved(bool SelectionChanged);
    void deleteSelection();
    void deleteBackward();
    void deleteForward();
    void moveCursorHorizontal(int32_t Direction, bool Extend);
    void moveCursorVertical(int32_t Direction, bool Extend);
    void moveCursorTo(size_t Line, size_t ColumnBytes, bool Extend);
    void splitLineAtCursor();
    void insertIndent();
    void removeIndent();
    // 码点列 ↔ 字节偏移(码点感知; 越界夹取).
    [[nodiscard]] size_t columnCodepointToBytes(size_t Line, size_t Codepoints) const;
    [[nodiscard]] size_t columnBytesToCodepoint(size_t Line, size_t Bytes) const;
    // 行内码点数.
    [[nodiscard]] size_t codepointCount(std::string_view Text) const;
    // 大小写感知的行内查找(WholeWord 时校验词边界; 冷路径).
    [[nodiscard]] bool lineContains(std::string_view Line) const;
    // 当前行前导缩进(空白前缀字节数).
    [[nodiscard]] size_t leadingWhitespaceBytes(size_t Line) const;

    // ---- 几何 ----
    [[nodiscard]] float naturalLineHeight() const;
    [[nodiscard]] size_t firstVisibleLine() const;
    [[nodiscard]] size_t visibleLineCount() const;
    [[nodiscard]] float gutterWidth() const;
    [[nodiscard]] float charWidth() const { return FontSize * 0.6f; }
    [[nodiscard]] Vec2f scrollRange() const;
    [[nodiscard]] bool applyScroll(float Dx, float Dy);
    // 光标 x(行前缀测量; 脏标缓存, 冷路径重算).
    [[nodiscard]] float cursorPixelX() const;
    // 选区边缘行前缀测量缓存(选区变化置脏).
    void ensureSelectionMetrics() const;
    void updateGutter() const;
    void updateMatchCache() const;

    // ---- 文档 ----
    std::vector<std::string> Lines;
    std::string Document;
    std::string Encoding{"utf-8"};
    bool DocumentTried{false};          // document 路径加载尝试(一次)
    float AutoSaveElapsed{0.0f};        // 自动保存计时
    size_t CursorLine{0};
    size_t CursorColumn{0};          // 行内字节偏移
    size_t SelectionAnchorLine{0};
    size_t SelectionAnchorColumn{0};
    bool SelectionActive{false};
    // IME 组合态(组合串起点; 更新/提交先删旧组合).
    size_t CompositionStartLine{0};
    size_t CompositionStartColumn{0};
    bool Composing{false};

    // ---- 撤销/重做 ----
    std::vector<std::string> UndoStack;
    std::vector<std::string> RedoStack;
    std::string PendingSnapshot;     // 编辑前快照(pushUndoSnapshot 暂存)
    bool UndoRedoEnabled{true};
    int32_t MaxUndoStack{1000};

    // ---- 排版引擎 ----
    std::unique_ptr<TextLayoutEngine> Engine;         // 全文排版(单色渲染)
    std::unique_ptr<TextLayoutEngine> CursorEngine;   // 行前缀测量(冷路径)
    std::unique_ptr<TextLayoutEngine> GutterEngine;   // 行号排版(行数变化重建)
    std::unique_ptr<TextLayoutEngine> ProbeEngine;    // 自然行高探测(冷路径)
    mutable std::string JoinedText;
    mutable bool EngineTextDirty{true};

    // ---- 几何缓存 ----
    float ScrollOffset{0};          // 垂直偏移(px)
    float ScrollX{0};               // 水平偏移(px)
    float ContentWidth{0};          // 内容宽度(onArrange 缓存)
    mutable float NaturalLineHeight{0};
    mutable float NaturalLineHeightFontSize{0};
    mutable float CursorPixelX{0};
    mutable bool CursorPixelXValid{false};
    mutable float SelectionStartX{0};
    mutable float SelectionEndX{0};
    mutable bool SelectionRectValid{false};
    mutable std::string GutterText;
    mutable bool GutterDirty{true};
    mutable std::vector<size_t> MatchLineCache;
    mutable bool MatchDirty{true};
    bool ReadyFired{false};

    // ---- 设置 ----
    ELineEnding LineEnding{ELineEnding::Auto};
    EScrollMode ScrollMode{EScrollMode::Vertical};
    bool ReadOnly{false};
    bool Modified{false};
    bool AutoSave{false};
    bool LargeFileMode{false};
    bool Virtualized{true};
    bool IncrementalLayout{true};
    bool MultiCursor{false};
    bool ColumnSelection{false};
    bool SelectAllOnFocus{false};
    bool CursorBlink{true};
    bool Editable{true};
    bool InputMethod{true};
    bool OverwriteMode{false};
    bool AutoIndent{true};
    bool IndentWithTabs{false};
    bool AutoCloseBrackets{true};
    bool AutoPairQuotes{true};
    bool BracketMatching{true};
    bool TrimTrailingWhitespaceOnSave{false};
    bool InsertFinalNewline{false};
    bool WordWrap{false};
    bool ShowLineNumbers{true};
    bool ShowGutter{true};
    bool ShowFoldGutter{true};
    bool ShowIndentGuides{true};
    bool ShowWhitespace{false};
    bool HighlightCurrentLine{true};
    bool Scrollable{true};
    bool ShowScrollbar{true};
    bool SmoothScroll{true};
    bool SyntaxHighlighting{true};
    bool CodeFolding{false};
    bool Autocomplete{false};
    bool ParameterHints{false};
    bool Diagnostics{false};
    bool SearchCaseSensitive{false};
    bool SearchWholeWord{false};
    bool SearchRegex{false};
    bool HighlightAll{true};
    bool CommandPalette{false};

    int32_t OverscanLines{16};
    int32_t ChunkSize{4096};
    int32_t MaxCachedLines{2048};
    int32_t IndentSize{4};
    int32_t TabWidth{4};
    int32_t AutocompleteDelay{150};
    int32_t AutocompleteMaxItems{20};
    int32_t CurrentMatchIndex{-1};

    int64_t MaxFileSize{0};

    float AutoSaveInterval{30.0f};
    float CursorBlinkInterval{0.5f};
    float CursorWidth{2.0f};
    float LineHeight{1.4f};
    float FontSize{14.0f};
    float FontWeight{400.0f};
    float LineNumberWidth{0.0f};
    float ScrollStep{48.0f};
    float ScrollbarThickness{10.0f};

    Color CursorColor{1.0f, 1.0f, 1.0f, 1.0f};
    Color CurrentLineColor{1.0f, 1.0f, 1.0f, 0.08f};
    Color SelectionColor{0.25f, 0.5f, 1.0f, 0.5f};
    Color BackgroundColor{0.12f, 0.12f, 0.12f, 1.0f};
    Color FontColor{0.86f, 0.86f, 0.86f, 1.0f};
    Color HighlightColor{1.0f, 0.86f, 0.0f, 0.63f};
    Color GutterColor{0.5f, 0.5f, 0.55f, 1.0f};
    Color GutterBackground{0.09f, 0.09f, 0.1f, 1.0f};

    Padding PaddingValue{};

    std::string Font;
    std::string RollbackFont;
    std::vector<std::string> FontFamily;
    std::string Language{"Plaintext"};
    std::string Theme{"Dark"};
    std::string SearchQuery;
    std::string ReplaceQuery;
    std::string LspServer;
    std::string Keybindings{"Default"};
    std::vector<EditorFoldedRange> FoldedRanges;
};

} // namespace caelum::ui
