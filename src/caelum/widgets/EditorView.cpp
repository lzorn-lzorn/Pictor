// EditorView.cpp — 可编辑代码编辑器实现(行数组 + 码点感知光标 + 撤销栈 +
// 虚拟化行渲染 + 语言分词注册表).

#include <caelum/widgets/EditorView.hpp>

#include <caelum/Error.hpp>
#include <caelum/FontService.hpp>
#include <caelum/PaintContext.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/widgets/ImageAsset.hpp>
#include <infra/string/Transcode.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>

namespace caelum::ui {

namespace {
using infra::unicode::impl::decodeCheckedUtf8;
using infra::unicode::EOnInvalid;

// 单词字符判定(全词匹配边界用; ASCII 字母数字与下划线).
bool isWordChar(char Ch) noexcept
{
    return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
           (Ch >= '0' && Ch <= '9') || Ch == '_';
}

// 全词边界: 命中区间两侧均非单词字符.
bool isWordBoundary(std::string_view Line, size_t Begin, size_t End) noexcept
{
    bool const LeftOk = Begin == 0 || !isWordChar(Line[Begin - 1]);
    bool const RightOk = End >= Line.size() || !isWordChar(Line[End]);
    return LeftOk && RightOk;
}

// 行注释级分词器(前缀 "//"; 关键字集合外置).
class LineCommentTokenizer final : public ILanguageTokenizer
{
public:
    explicit LineCommentTokenizer(std::span<std::string_view const> Words)
        : WordList(Words.begin(), Words.end())
    {
    }

    size_t lineCommentOffset(std::string_view Line) const override
    {
        return Line.find("//");
    }

    std::span<std::string_view const> keywords() const override
    {
        return WordList;
    }

private:
    std::vector<std::string_view> WordList;
};

// 无注释/无关键字(Plaintext).
class PlaintextTokenizer final : public ILanguageTokenizer
{
public:
    size_t lineCommentOffset(std::string_view) const override
    {
        return std::string_view::npos;
    }

    std::span<std::string_view const> keywords() const override
    {
        return {};
    }
};

inline constexpr std::string_view CppKeywords[] = {
    "alignas", "alignof", "auto", "bool", "break", "case", "catch", "char",
    "class", "const", "constexpr", "continue", "default", "delete", "do",
    "double", "else", "enum", "explicit", "false", "float", "for", "friend",
    "if", "inline", "int", "long", "namespace", "new", "nullptr", "operator",
    "private", "protected", "public", "return", "short", "signed", "sizeof",
    "static", "struct", "switch", "template", "this", "throw", "true", "try",
    "typedef", "typename", "union", "unsigned", "using", "virtual", "void",
    "volatile", "while", "include", "define",
};

inline constexpr std::string_view JsonKeywords[] = {"true", "false", "null"};

// 内置语言注册(静态初始化期执行).
struct RegisterBuiltinLanguages
{
    RegisterBuiltinLanguages()
    {
        LanguageTokenizerRegistry::instance().add(
            "Plaintext", std::make_unique<PlaintextTokenizer>());
        LanguageTokenizerRegistry::instance().add(
            "Json", std::make_unique<LineCommentTokenizer>(JsonKeywords));
        LanguageTokenizerRegistry::instance().add(
            "Cpp", std::make_unique<LineCommentTokenizer>(CppKeywords));
    }
} const GRegisterBuiltinLanguages;

} // namespace

// ============================ 语言分词注册表 ================================

LanguageTokenizerRegistry& LanguageTokenizerRegistry::instance() noexcept
{
    static LanguageTokenizerRegistry Registry;
    return Registry;
}

void LanguageTokenizerRegistry::add(std::string_view Language,
                                    std::unique_ptr<ILanguageTokenizer> Tokenizer)
{
    Tokenizers[std::string(Language)] = std::move(Tokenizer);
}

ILanguageTokenizer const* LanguageTokenizerRegistry::find(std::string_view Language) const noexcept
{
    auto const Found = Tokenizers.find(std::string(Language));
    return Found == Tokenizers.end() ? nullptr : Found->second.get();
}

// ============================ 构造与文档 ====================================

EditorView::EditorView()
    : Engine(FontService::self().createTextLayoutEngine()),
      CursorEngine(FontService::self().createTextLayoutEngine()),
      GutterEngine(FontService::self().createTextLayoutEngine()),
      ProbeEngine(FontService::self().createTextLayoutEngine())
{
    setAcceptEvents(true);
    setFocusable(true);
    Engine->setFontSize(FontSize);
    Engine->setColor(FontColor);
}

void EditorView::setText(std::string Value)
{
    replaceLinesFromText(Value);
    CursorLine = 0;
    CursorColumn = 0;
    SelectionActive = false;
    UndoStack.clear();
    RedoStack.clear();
    EngineTextDirty = true;
    MatchDirty = true;
    GutterDirty = true;
    CursorPixelXValid = false;
    SelectionRectValid = false;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

std::string EditorView::text() const
{
    return joinLines();
}

void EditorView::ensureDocumentLoaded()
{
    if (DocumentTried || Document.empty() || !Lines.empty())
    {
        return;
    }
    DocumentTried = true;
    // document 路径加载(候选规则与图片资产一致; 编码 BOM 优先).
    std::string ActualEncoding;
    std::string Content = loadTextFileAsset(Document, Encoding, &ActualEncoding);
    if (Content.empty() && !Document.empty())
    {
        invokeWidgetHandler(*this, EWidgetEvent::Error, Point{});
        return;
    }
    // 行尾检测(Auto): CRLF 占比过半则记作 Crlf, 保存时按声明转换.
    if (LineEnding == ELineEnding::Auto)
    {
        size_t Crlf = 0;
        size_t Lf = 0;
        for (size_t I = 0; I + 1 < Content.size(); ++I)
        {
            if (Content[I] == '\n')
            {
                ++Lf;
                if (I > 0 && Content[I - 1] == '\r')
                {
                    ++Crlf;
                }
            }
        }
        LineEnding = (Crlf > 0 && Crlf * 2 >= Lf) ? ELineEnding::Crlf : ELineEnding::Lf;
    }
    setText(std::move(Content));
    setModified(false);
    invokeWidgetHandler(*this, EWidgetEvent::Ready, Point{});
}

bool EditorView::saveDocument()
{
    if (Document.empty())
    {
        return false;
    }
    std::string Content = joinLines();
    // 行尾转换(按声明; Auto 已检测为 Lf/Crlf).
    if (LineEnding == ELineEnding::Crlf || LineEnding == ELineEnding::Cr)
    {
        std::string Converted;
        Converted.reserve(Content.size() + Content.size() / 16);
        char const* Ending = LineEnding == ELineEnding::Crlf ? "\r\n" : "\r";
        for (size_t I = 0; I < Content.size(); ++I)
        {
            if (Content[I] == '\n')
            {
                Converted += Ending;
            }
            else
            {
                Converted += Content[I];
            }
        }
        Content = std::move(Converted);
    }
    std::ofstream File(Document, std::ios::binary | std::ios::trunc);
    if (!File)
    {
        invokeWidgetHandler(*this, EWidgetEvent::Error, Point{});
        return false;
    }
    File << Content;
    setModified(false);
    invokeWidgetHandler(*this, EWidgetEvent::Save, Point{});
    return true;
}

void EditorView::onTick(float DeltaSeconds)
{
    // 自动保存(modified 时按间隔落盘).
    AutoSaveElapsed += DeltaSeconds;
    if (AutoSaveElapsed >= std::max(0.1f, AutoSaveInterval))
    {
        AutoSaveElapsed = 0.0f;
        saveDocument();
    }
}

void EditorView::replaceLinesFromText(std::string const& Text)
{
    Lines.clear();
    size_t Pos = 0;
    while (true)
    {
        size_t const End = Text.find('\n', Pos);
        std::string_view Seg = End == std::string::npos
            ? std::string_view(Text).substr(Pos)
            : std::string_view(Text).substr(Pos, End - Pos);
        if (!Seg.empty() && Seg.back() == '\r')
        {
            Seg.remove_suffix(1);   // CRLF/CR 归一化
        }
        Lines.emplace_back(Seg);
        if (End == std::string::npos)
        {
            break;
        }
        Pos = End + 1;
    }
}

std::string EditorView::joinLines() const
{
    std::string Out;
    size_t Total = 0;
    for (std::string const& Line : Lines)
    {
        Total += Line.size() + 1;
    }
    Out.reserve(Total > 0 ? Total - 1 : 0);
    for (size_t I = 0; I < Lines.size(); ++I)
    {
        if (I > 0)
        {
            Out += '\n';
        }
        Out += Lines[I];
    }
    return Out;
}

void EditorView::syncEngineText() const
{
    if (!EngineTextDirty)
    {
        return;
    }
    JoinedText = joinLines();
    Engine->setText(JoinedText);
    EngineTextDirty = false;
}

std::string const& EditorView::line(size_t Index) const
{
    static std::string const Empty;
    return Index < Lines.size() ? Lines[Index] : Empty;
}

// ============================ 编辑原语 ======================================

void EditorView::pushUndoSnapshot()
{
    PendingSnapshot = joinLines();
}

void EditorView::notifyEdited()
{
    std::string const Now = joinLines();
    if (UndoRedoEnabled && Now != PendingSnapshot)
    {
        UndoStack.push_back(std::move(PendingSnapshot));
        if (MaxUndoStack > 0)
        {
            while (UndoStack.size() > static_cast<size_t>(MaxUndoStack))
            {
                UndoStack.erase(UndoStack.begin());
            }
        }
        RedoStack.clear();
        Modified = true;
    }
    PendingSnapshot.clear();
    EngineTextDirty = true;
    MatchDirty = true;
    GutterDirty = true;
    CursorPixelXValid = false;
    SelectionRectValid = false;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    if (!SearchQuery.empty())
    {
        updateMatchCache();
        invokeWidgetHandler(*this, EWidgetEvent::SearchResult, Point{});
    }
}

void EditorView::notifyCursorMoved(bool SelectionChanged)
{
    CursorPixelXValid = false;
    SelectionRectValid = false;
    invalidate(EInvalidationReason::Paint);
    invokeWidgetHandler(*this, EWidgetEvent::CursorChange, Point{});
    if (SelectionChanged)
    {
        invokeWidgetHandler(*this, EWidgetEvent::SelectionChange, Point{});
    }
}

void EditorView::undo()
{
    if (!UndoRedoEnabled || UndoStack.empty())
    {
        return;
    }
    RedoStack.push_back(joinLines());
    std::string Snapshot = std::move(UndoStack.back());
    UndoStack.pop_back();
    replaceLinesFromText(Snapshot);
    CursorLine = 0;
    CursorColumn = 0;
    SelectionActive = false;
    EngineTextDirty = true;
    MatchDirty = true;
    GutterDirty = true;
    CursorPixelXValid = false;
    SelectionRectValid = false;
    Modified = true;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    invokeWidgetHandler(*this, EWidgetEvent::Undo, Point{});
}

void EditorView::redo()
{
    if (!UndoRedoEnabled || RedoStack.empty())
    {
        return;
    }
    UndoStack.push_back(joinLines());
    std::string Snapshot = std::move(RedoStack.back());
    RedoStack.pop_back();
    replaceLinesFromText(Snapshot);
    CursorLine = 0;
    CursorColumn = 0;
    SelectionActive = false;
    EngineTextDirty = true;
    MatchDirty = true;
    GutterDirty = true;
    CursorPixelXValid = false;
    SelectionRectValid = false;
    Modified = true;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
    invokeWidgetHandler(*this, EWidgetEvent::Redo, Point{});
}

void EditorView::deleteSelection()
{
    if (!SelectionActive)
    {
        return;
    }
    // 归一化为 (起点 ≤ 终点).
    size_t SL, SC, EL, EC;
    if (std::make_pair(SelectionAnchorLine, SelectionAnchorColumn) <=
        std::make_pair(CursorLine, CursorColumn))
    {
        SL = SelectionAnchorLine;
        SC = SelectionAnchorColumn;
        EL = CursorLine;
        EC = CursorColumn;
    }
    else
    {
        SL = CursorLine;
        SC = CursorColumn;
        EL = SelectionAnchorLine;
        EC = SelectionAnchorColumn;
    }
    if (SL == EL)
    {
        Lines[SL].erase(SC, EC - SC);
    }
    else
    {
        Lines[SL].erase(SC);
        Lines[SL] += Lines[EL].substr(EC);
        Lines.erase(Lines.begin() + static_cast<ptrdiff_t>(SL) + 1,
                    Lines.begin() + static_cast<ptrdiff_t>(EL) + 1);
    }
    CursorLine = SL;
    CursorColumn = SC;
    SelectionActive = false;
}

void EditorView::deleteBackward()
{
    if (SelectionActive)
    {
        deleteSelection();
        return;
    }
    if (CursorColumn > 0)
    {
        // 回退一个码点(最多 4 字节; 与 TextInput 同法).
        size_t Start = CursorColumn;
        while (Start > 0 && CursorColumn - Start < 4)
        {
            char32_t Ch;
            uint32_t Units;
            if (decodeCheckedUtf8(Lines[CursorLine].data() + Start - 1,
                                  CursorColumn - (Start - 1), EOnInvalid::Replace, &Ch, &Units) &&
                Start - 1 + Units == CursorColumn)
            {
                Lines[CursorLine].erase(Start - 1, Units);
                CursorColumn = Start - 1;
                return;
            }
            --Start;
        }
        Lines[CursorLine].erase(CursorColumn - 1, 1);
        --CursorColumn;
        return;
    }
    if (CursorLine > 0)
    {
        // 行首退格: 与上行合并.
        size_t const PrevSize = Lines[CursorLine - 1].size();
        Lines[CursorLine - 1] += Lines[CursorLine];
        Lines.erase(Lines.begin() + static_cast<ptrdiff_t>(CursorLine));
        --CursorLine;
        CursorColumn = PrevSize;
    }
}

void EditorView::deleteForward()
{
    if (SelectionActive)
    {
        deleteSelection();
        return;
    }
    if (CursorColumn < Lines[CursorLine].size())
    {
        char32_t Ch;
        uint32_t Units;
        if (decodeCheckedUtf8(Lines[CursorLine].data() + CursorColumn,
                              Lines[CursorLine].size() - CursorColumn,
                              EOnInvalid::Replace, &Ch, &Units))
        {
            Lines[CursorLine].erase(CursorColumn, Units);
        }
        else
        {
            Lines[CursorLine].erase(CursorColumn, 1);
        }
        return;
    }
    if (CursorLine + 1 < Lines.size())
    {
        // 行尾删除: 与下行合并.
        Lines[CursorLine] += Lines[CursorLine + 1];
        Lines.erase(Lines.begin() + static_cast<ptrdiff_t>(CursorLine) + 1);
    }
}

void EditorView::moveCursorTo(size_t Line, size_t ColumnBytes, bool Extend)
{
    if (Lines.empty())
    {
        return;
    }
    Line = std::min(Line, Lines.size() - 1);
    ColumnBytes = std::min(ColumnBytes, Lines[Line].size());
    bool const SelectionChanged = Extend ? !SelectionActive : SelectionActive;
    if (Extend)
    {
        if (!SelectionActive)
        {
            SelectionAnchorLine = CursorLine;
            SelectionAnchorColumn = CursorColumn;
            SelectionActive = true;
        }
    }
    else
    {
        SelectionActive = false;
    }
    CursorLine = Line;
    CursorColumn = ColumnBytes;
    notifyCursorMoved(SelectionChanged);
}

void EditorView::moveCursorHorizontal(int32_t Direction, bool Extend)
{
    if (Direction < 0)
    {
        if (CursorColumn > 0)
        {
            size_t Start = CursorColumn;
            while (Start > 0 && CursorColumn - Start < 4)
            {
                char32_t Ch;
                uint32_t Units;
                if (decodeCheckedUtf8(Lines[CursorLine].data() + Start - 1,
                                      CursorColumn - (Start - 1), EOnInvalid::Replace,
                                      &Ch, &Units) &&
                    Start - 1 + Units == CursorColumn)
                {
                    moveCursorTo(CursorLine, Start - 1, Extend);
                    return;
                }
                --Start;
            }
            moveCursorTo(CursorLine, CursorColumn - 1, Extend);
        }
        else if (CursorLine > 0)
        {
            moveCursorTo(CursorLine - 1, Lines[CursorLine - 1].size(), Extend);
        }
        return;
    }
    if (CursorColumn < Lines[CursorLine].size())
    {
        char32_t Ch;
        uint32_t Units;
        if (decodeCheckedUtf8(Lines[CursorLine].data() + CursorColumn,
                              Lines[CursorLine].size() - CursorColumn,
                              EOnInvalid::Replace, &Ch, &Units))
        {
            moveCursorTo(CursorLine, CursorColumn + Units, Extend);
        }
        else
        {
            moveCursorTo(CursorLine, CursorColumn + 1, Extend);
        }
    }
    else if (CursorLine + 1 < Lines.size())
    {
        moveCursorTo(CursorLine + 1, 0, Extend);
    }
}

void EditorView::moveCursorVertical(int32_t Direction, bool Extend)
{
    size_t Target = CursorLine;
    if (Direction < 0)
    {
        Target = CursorLine > 0 ? CursorLine - 1 : 0;
    }
    else if (CursorLine + 1 < Lines.size())
    {
        Target = CursorLine + 1;
    }
    size_t const Codepoints = columnBytesToCodepoint(CursorLine, CursorColumn);
    moveCursorTo(Target, columnCodepointToBytes(Target, Codepoints), Extend);
}

void EditorView::splitLineAtCursor()
{
    pushUndoSnapshot();
    if (SelectionActive)
    {
        deleteSelection();
    }
    size_t const Indent = AutoIndent ? leadingWhitespaceBytes(CursorLine) : 0;
    std::string Tail = Lines[CursorLine].substr(CursorColumn);
    Lines[CursorLine].erase(CursorColumn);
    std::string NewLine = Lines[CursorLine].substr(0, Indent) + Tail;
    Lines.insert(Lines.begin() + static_cast<ptrdiff_t>(CursorLine) + 1, std::move(NewLine));
    ++CursorLine;
    CursorColumn = Indent;
    notifyEdited();
}

void EditorView::insertIndent()
{
    pushUndoSnapshot();
    if (SelectionActive)
    {
        deleteSelection();
    }
    std::string const Unit = IndentWithTabs
        ? std::string("\t")
        : std::string(static_cast<size_t>(std::max(1, IndentSize)), ' ');
    Lines[CursorLine].insert(CursorColumn, Unit);
    CursorColumn += Unit.size();
    notifyEdited();
}

void EditorView::removeIndent()
{
    if (SelectionActive)
    {
        pushUndoSnapshot();
        deleteSelection();
        notifyEdited();
        return;
    }
    std::string& Line = Lines[CursorLine];
    size_t Remove = 0;
    if (IndentWithTabs)
    {
        Remove = !Line.empty() && Line[0] == '\t' ? 1 : 0;
    }
    else
    {
        Remove = std::min(leadingWhitespaceBytes(CursorLine), static_cast<size_t>(std::max(1, IndentSize)));
    }
    if (Remove == 0)
    {
        return;
    }
    pushUndoSnapshot();
    Line.erase(0, Remove);
    CursorColumn = CursorColumn >= Remove ? CursorColumn - Remove : 0;
    notifyEdited();
}

void EditorView::insertText(std::string_view Text, bool BypassAutoPair)
{
    if (!Editable || ReadOnly || Text.empty())
    {
        return;
    }
    // '\r' 归一化('\r\n' → '\n', 孤立 '\r' → '\n').
    std::string Normalized;
    Normalized.reserve(Text.size());
    for (size_t I = 0; I < Text.size(); ++I)
    {
        char const Ch = Text[I];
        if (Ch == '\r')
        {
            Normalized += '\n';
            if (I + 1 < Text.size() && Text[I + 1] == '\n')
            {
                ++I;
            }
        }
        else
        {
            Normalized += Ch;
        }
    }
    // 单码点括号/引号自动配对(组合串/粘贴直插时跳过).
    if (!BypassAutoPair && Normalized.size() <= 4)
    {
        char32_t Ch;
        uint32_t Units;
        if (decodeCheckedUtf8(Normalized.data(), Normalized.size(), EOnInvalid::Replace,
                              &Ch, &Units) &&
            Units == Normalized.size())
        {
            char Closing = '\0';
            if (AutoCloseBrackets)
            {
                switch (Ch)
                {
                    case U'{': Closing = '}'; break;
                    case U'(': Closing = ')'; break;
                    case U'[': Closing = ']'; break;
                    default: break;
                }
            }
            if (Closing == '\0' && AutoPairQuotes && (Ch == U'"' || Ch == U'\''))
            {
                Closing = Ch == U'"' ? '"' : '\'';
            }
            if (Closing != '\0')
            {
                pushUndoSnapshot();
                if (SelectionActive)
                {
                    deleteSelection();
                }
                Lines[CursorLine].insert(CursorColumn, Normalized);
                Lines[CursorLine].insert(CursorColumn + Normalized.size(), 1, Closing);
                CursorColumn += Normalized.size();
                notifyEdited();
                scrollToCursor();
                return;
            }
        }
    }
    // 多行插入.
    pushUndoSnapshot();
    if (SelectionActive)
    {
        deleteSelection();
    }
    size_t SegmentCount = 1;
    for (char Ch : Normalized)
    {
        if (Ch == '\n')
        {
            ++SegmentCount;
        }
    }
    std::string const Prefix = Lines[CursorLine].substr(0, CursorColumn);
    std::string const Suffix = Lines[CursorLine].substr(CursorColumn);
    size_t Pos = 0;
    size_t SegmentIndex = 0;
    while (true)
    {
        size_t const End = Normalized.find('\n', Pos);
        std::string_view const Segment = End == std::string::npos
            ? std::string_view(Normalized).substr(Pos)
            : std::string_view(Normalized).substr(Pos, End - Pos);
        if (SegmentIndex == 0)
        {
            Lines[CursorLine] = Prefix + std::string(Segment);
        }
        else
        {
            Lines.insert(Lines.begin() + static_cast<ptrdiff_t>(CursorLine) +
                             static_cast<ptrdiff_t>(SegmentIndex),
                         std::string(Segment));
        }
        ++SegmentIndex;
        if (End == std::string::npos)
        {
            break;
        }
        Pos = End + 1;
    }
    size_t const NewLine = CursorLine + SegmentCount - 1;
    Lines[NewLine] += Suffix;
    CursorLine = NewLine;
    CursorColumn = Lines[NewLine].size() - Suffix.size();
    notifyEdited();
    scrollToCursor();
}

void EditorView::selectAll()
{
    if (Lines.empty())
    {
        return;
    }
    SelectionAnchorLine = 0;
    SelectionAnchorColumn = 0;
    CursorLine = Lines.size() - 1;
    CursorColumn = Lines.back().size();
    SelectionActive = !(Lines.size() == 1 && Lines[0].empty());
    notifyCursorMoved(true);
}

void EditorView::clearSelection() noexcept
{
    if (!SelectionActive)
    {
        return;
    }
    SelectionActive = false;
    CursorPixelXValid = false;
    SelectionRectValid = false;
    invalidate(EInvalidationReason::Paint);
}

std::string EditorView::selectedText() const
{
    if (!SelectionActive)
    {
        return {};
    }
    size_t SL, SC, EL, EC;
    if (std::make_pair(SelectionAnchorLine, SelectionAnchorColumn) <=
        std::make_pair(CursorLine, CursorColumn))
    {
        SL = SelectionAnchorLine;
        SC = SelectionAnchorColumn;
        EL = CursorLine;
        EC = CursorColumn;
    }
    else
    {
        SL = CursorLine;
        SC = CursorColumn;
        EL = SelectionAnchorLine;
        EC = SelectionAnchorColumn;
    }
    if (SL == EL)
    {
        return Lines[SL].substr(SC, EC - SC);
    }
    std::string Out = Lines[SL].substr(SC);
    for (size_t L = SL + 1; L < EL; ++L)
    {
        Out += '\n';
        Out += Lines[L];
    }
    Out += '\n';
    Out += Lines[EL].substr(0, EC);
    return Out;
}

void EditorView::setCursor(int32_t Line, int32_t Column)
{
    if (Lines.empty())
    {
        return;
    }
    size_t const TargetLine = std::min(static_cast<size_t>(std::max(0, Line)), Lines.size() - 1);
    size_t const Codepoints = static_cast<size_t>(std::max(0, Column));
    moveCursorTo(TargetLine, columnCodepointToBytes(TargetLine, Codepoints), false);
}

void EditorView::setSelection(int32_t AnchorLine, int32_t AnchorColumn,
                              int32_t ActiveLine, int32_t ActiveColumn)
{
    if (Lines.empty())
    {
        return;
    }
    size_t const LastLine = Lines.size() - 1;
    size_t const ALine = std::min(static_cast<size_t>(std::max(0, AnchorLine)), LastLine);
    size_t const BLine = std::min(static_cast<size_t>(std::max(0, ActiveLine)), LastLine);
    size_t const ABytes = columnCodepointToBytes(ALine, static_cast<size_t>(std::max(0, AnchorColumn)));
    size_t const BBytes = columnCodepointToBytes(BLine, static_cast<size_t>(std::max(0, ActiveColumn)));
    std::pair<size_t, size_t> const A{ALine, ABytes};
    std::pair<size_t, size_t> const B{BLine, BBytes};
    auto const [Min, Max] = std::minmax(A, B);
    SelectionAnchorLine = Min.first;
    SelectionAnchorColumn = Min.second;
    CursorLine = Max.first;
    CursorColumn = Max.second;
    SelectionActive = Min != Max;
    notifyCursorMoved(true);
}

size_t EditorView::codepointCount(std::string_view Text) const
{
    size_t Count = 0;
    size_t Offset = 0;
    while (Offset < Text.size())
    {
        char32_t Ch;
        uint32_t Units;
        if (!decodeCheckedUtf8(Text.data() + Offset, Text.size() - Offset,
                               EOnInvalid::Replace, &Ch, &Units))
        {
            break;
        }
        Offset += Units;
        ++Count;
    }
    return Count;
}

size_t EditorView::columnBytesToCodepoint(size_t Line, size_t Bytes) const
{
    std::string_view const Text = Lines[Line];
    size_t Count = 0;
    size_t Offset = 0;
    while (Offset < Text.size() && Offset < Bytes)
    {
        char32_t Ch;
        uint32_t Units;
        if (!decodeCheckedUtf8(Text.data() + Offset, Text.size() - Offset,
                               EOnInvalid::Replace, &Ch, &Units))
        {
            break;
        }
        Offset += Units;
        ++Count;
    }
    return Count;
}

size_t EditorView::columnCodepointToBytes(size_t Line, size_t Codepoints) const
{
    std::string_view const Text = Lines[Line];
    size_t Count = 0;
    size_t Offset = 0;
    while (Offset < Text.size() && Count < Codepoints)
    {
        char32_t Ch;
        uint32_t Units;
        if (!decodeCheckedUtf8(Text.data() + Offset, Text.size() - Offset,
                               EOnInvalid::Replace, &Ch, &Units))
        {
            break;
        }
        Offset += Units;
        ++Count;
    }
    return Offset;
}

size_t EditorView::leadingWhitespaceBytes(size_t Line) const
{
    std::string const& Text = Lines[Line];
    size_t Count = 0;
    while (Count < Text.size() && (Text[Count] == ' ' || Text[Count] == '\t'))
    {
        ++Count;
    }
    return Count;
}

bool EditorView::lineContains(std::string_view Line) const
{
    if (SearchQuery.empty() || SearchQuery.size() > Line.size())
    {
        return false;
    }
    auto const HitMatches = [&](size_t Begin, size_t End) -> bool {
        return !SearchWholeWord || isWordBoundary(Line, Begin, End);
    };
    if (SearchCaseSensitive)
    {
        size_t const Hit = Line.find(SearchQuery);
        return Hit != std::string_view::npos && HitMatches(Hit, Hit + SearchQuery.size());
    }
    // 大小写不敏感逐字符比较(冷路径; 缓存于 MatchLineCache).
    for (size_t I = 0; I + SearchQuery.size() <= Line.size(); ++I)
    {
        bool Match = true;
        for (size_t J = 0; J < SearchQuery.size(); ++J)
        {
            char A = Line[I + J];
            char B = SearchQuery[J];
            if (A >= 'A' && A <= 'Z')
            {
                A = static_cast<char>(A + ('a' - 'A'));
            }
            if (B >= 'A' && B <= 'Z')
            {
                B = static_cast<char>(B + ('a' - 'A'));
            }
            if (A != B)
            {
                Match = false;
                break;
            }
        }
        if (Match && HitMatches(I, I + SearchQuery.size()))
        {
            return true;
        }
    }
    return false;
}

void EditorView::updateMatchCache() const
{
    if (!MatchDirty)
    {
        return;
    }
    MatchLineCache.clear();
    if (!SearchQuery.empty())
    {
        for (size_t I = 0; I < Lines.size(); ++I)
        {
            if (lineContains(Lines[I]))
            {
                MatchLineCache.push_back(I);
            }
        }
    }
    MatchDirty = false;
}

size_t EditorView::matchCount() const
{
    updateMatchCache();
    return MatchLineCache.size();
}

// ============================ 几何 ==========================================

float EditorView::naturalLineHeight() const
{
    if (NaturalLineHeight > 0.0f && NaturalLineHeightFontSize == FontSize)
    {
        return NaturalLineHeight;
    }
    ProbeEngine->setFontSize(FontSize);
    ProbeEngine->setText("0\n0");
    float const Two = ProbeEngine->measure().y();
    NaturalLineHeight = Two > 0.0f ? Two * 0.5f : FontSize * 1.2f;
    NaturalLineHeightFontSize = FontSize;
    return NaturalLineHeight;
}

size_t EditorView::firstVisibleLine() const
{
    float const LineH = naturalLineHeight();
    return static_cast<size_t>(std::max(0.0f, ScrollOffset) / std::max(1e-3f, LineH));
}

size_t EditorView::visibleLineCount() const
{
    Rect const B = bounds();
    float const ViewH = std::max(0.0f, B.H - PaddingValue.vertical());
    float const LineH = naturalLineHeight();
    size_t const First = firstVisibleLine();
    size_t const Fit = static_cast<size_t>(std::ceil(ViewH / std::max(1e-3f, LineH))) + 1;
    return std::min(Lines.size() - std::min(First, Lines.size()), Fit);
}

float EditorView::gutterWidth() const
{
    if (!ShowLineNumbers)
    {
        return ShowGutter ? 8.0f : 0.0f;
    }
    if (LineNumberWidth > 0)
    {
        return LineNumberWidth;
    }
    size_t Digits = 1;
    for (size_t N = std::max<size_t>(1, Lines.size()); N >= 10; N /= 10)
    {
        ++Digits;
    }
    return static_cast<float>(Digits) * charWidth() + 12.0f;
}

Vec2f EditorView::scrollRange() const
{
    Rect const B = bounds();
    float const ContentX = PaddingValue.L + gutterWidth();
    float const ViewW = std::max(0.0f, B.W - ContentX - PaddingValue.R);
    float const ViewH = std::max(0.0f, B.H - PaddingValue.T - PaddingValue.B);
    float const LineH = naturalLineHeight();
    float const ContentH = static_cast<float>(Lines.size()) * LineH;
    float const RangeX = WordWrap ? 0.0f : std::max(0.0f, ContentWidth + 8.0f - ViewW);
    return {RangeX, std::max(0.0f, ContentH - ViewH)};
}

bool EditorView::applyScroll(float Dx, float Dy)
{
    if (!Scrollable)
    {
        return false;
    }
    bool const ScrollsX = ScrollMode == EScrollMode::Horizontal || ScrollMode == EScrollMode::Both;
    bool const ScrollsY = ScrollMode == EScrollMode::Vertical || ScrollMode == EScrollMode::Both;
    Vec2f const Range = scrollRange();
    Vec2f New{ScrollX, ScrollOffset};
    bool AtEdge = true;
    if (ScrollsX && Dx != 0)
    {
        New.x() = std::clamp(ScrollX + Dx, 0.0f, Range.x());
        AtEdge = AtEdge && (New.x() == ScrollX);
    }
    if (ScrollsY && Dy != 0)
    {
        New.y() = std::clamp(ScrollOffset + Dy, 0.0f, Range.y());
        AtEdge = AtEdge && (New.y() == ScrollOffset);
    }
    if (New != Vec2f{ScrollX, ScrollOffset})
    {
        ScrollX = New.x();
        ScrollOffset = New.y();
        invalidate(EInvalidationReason::IVisual);
        invokeWidgetHandler(*this, EWidgetEvent::Scroll, Point{});
        return true;
    }
    return !AtEdge;
}

void EditorView::scrollTo(Vec2f Value)
{
    Vec2f const Range = scrollRange();
    Vec2f const Clamped{std::clamp(Value.x(), 0.0f, Range.x()),
                        std::clamp(Value.y(), 0.0f, Range.y())};
    if (Clamped == Vec2f{ScrollX, ScrollOffset})
    {
        return;
    }
    ScrollX = Clamped.x();
    ScrollOffset = Clamped.y();
    invalidate(EInvalidationReason::IVisual);
    invokeWidgetHandler(*this, EWidgetEvent::Scroll, Point{});
}

void EditorView::setScrollOffset(Vec2f Value)
{
    scrollTo(Value);
}

void EditorView::scrollToCursor()
{
    Rect const B = bounds();
    float const LineH = naturalLineHeight();
    float const ContentX = PaddingValue.L + gutterWidth();
    float const ViewW = std::max(0.0f, B.W - ContentX - PaddingValue.R);
    float const ViewH = std::max(0.0f, B.H - PaddingValue.T - PaddingValue.B);
    Vec2f const Range = scrollRange();
    float NewY = ScrollOffset;
    float const Top = static_cast<float>(CursorLine) * LineH;
    if (NewY > Top)
    {
        NewY = Top;
    }
    else if (NewY + ViewH < Top + LineH)
    {
        NewY = Top + LineH - ViewH;
    }
    NewY = std::clamp(NewY, 0.0f, Range.y());
    float NewX = ScrollX;
    if (!WordWrap)
    {
        float const CX = cursorPixelX();
        if (NewX > CX)
        {
            NewX = CX;
        }
        else if (NewX + ViewW < CX + CursorWidth)
        {
            NewX = CX + CursorWidth - ViewW;
        }
        NewX = std::clamp(NewX, 0.0f, Range.x());
    }
    if (NewX != ScrollX || NewY != ScrollOffset)
    {
        ScrollX = NewX;
        ScrollOffset = NewY;
        invalidate(EInvalidationReason::IVisual);
        invokeWidgetHandler(*this, EWidgetEvent::Scroll, Point{});
    }
}

float EditorView::cursorPixelX() const
{
    if (CursorPixelXValid)
    {
        return CursorPixelX;
    }
    CursorEngine->setFontSize(FontSize);
    if (CursorLine < Lines.size() && CursorColumn > 0)
    {
        CursorEngine->setText(std::string_view(Lines[CursorLine]).substr(0, CursorColumn));
    }
    else
    {
        CursorEngine->setText(std::string_view{});
    }
    CursorPixelX = CursorEngine->measure().x();
    CursorPixelXValid = true;
    return CursorPixelX;
}

void EditorView::ensureSelectionMetrics() const
{
    if (SelectionRectValid)
    {
        return;
    }
    SelectionRectValid = true;
    auto const A = std::make_pair(SelectionAnchorLine, SelectionAnchorColumn);
    auto const B = std::make_pair(CursorLine, CursorColumn);
    auto const [Min, Max] = std::minmax(A, B);
    CursorEngine->setFontSize(FontSize);
    CursorEngine->setText(std::string_view(Lines[Min.first]).substr(0, Min.second));
    SelectionStartX = CursorEngine->measure().x();
    CursorEngine->setText(std::string_view(Lines[Max.first]).substr(0, Max.second));
    SelectionEndX = CursorEngine->measure().x();
}

void EditorView::updateGutter() const
{
    if (!GutterDirty)
    {
        return;
    }
    GutterDirty = false;
    GutterText.clear();
    GutterText.reserve(Lines.size() * 6);
    for (size_t I = 0; I < Lines.size(); ++I)
    {
        GutterText += std::to_string(I + 1);
        GutterText += '\n';
    }
    GutterEngine->setFontSize(FontSize);
    GutterEngine->setColor(GutterColor);
    GutterEngine->setText(GutterText);
}

// ============================ 布局与绘制 ====================================

Vec2f EditorView::onMeasure(MeasureConstraints Constraints) const
{
    float const W = std::isfinite(Constraints.MaxW) ? std::min(640.0f, Constraints.MaxW) : 640.0f;
    float const H = std::isfinite(Constraints.MaxH) ? std::min(360.0f, Constraints.MaxH) : 360.0f;
    return {W, H};
}

void EditorView::onArrange(Rect)
{
    syncEngineText();
    Rect const B = bounds();
    float const ViewW = std::max(0.0f, B.W - PaddingValue.horizontal() - gutterWidth());
    Engine->setMaxWidth(WordWrap ? ViewW : 0.0f);
    ContentWidth = WordWrap ? 0.0f : Engine->measure().x();
    Vec2f const Range = scrollRange();
    ScrollX = std::clamp(ScrollX, 0.0f, Range.x());
    ScrollOffset = std::clamp(ScrollOffset, 0.0f, Range.y());
    if (!ReadyFired)
    {
        ReadyFired = true;
        invokeWidgetHandler(*this, EWidgetEvent::Ready, Point{});
    }
}

void EditorView::onPaint(PaintContext& Context) const
{
    const_cast<EditorView*>(this)->ensureDocumentLoaded();   // document 惰性加载
    syncEngineText();
    Rect const B = bounds();
    if (BackgroundColor.a() > 0)
    {
        Context.fillRect({0, 0, B.W, B.H}, BackgroundColor);
    }
    float const GutterW = gutterWidth();
    float const ContentX = PaddingValue.L + GutterW;
    float const ViewW = std::max(1.0f, B.W - ContentX - PaddingValue.R);
    float const ViewH = std::max(1.0f, B.H - PaddingValue.T - PaddingValue.B);
    float const LineH = naturalLineHeight();
    size_t const First = firstVisibleLine();
    size_t const Count = visibleLineCount();
    float const FullWidth = std::max(ViewW + ScrollX, ContentWidth + 8.0f);

    Context.pushClip({0, 0, B.W, B.H});

    // 行号栏底色.
    if (GutterW > 0 && GutterBackground.a() > 0)
    {
        Context.fillRect({PaddingValue.L, 0, GutterW - 4.0f, B.H}, GutterBackground);
    }

    // ---- 文本区(平移变换; 滚动热路径零分配) ----
    Context.pushClip({ContentX, PaddingValue.T, ViewW, ViewH});
    Context.pushTransform(Transform{1, 0, 0, 1,
                                    ContentX - ScrollX,
                                    PaddingValue.T - ScrollOffset});

    // 当前行高亮.
    if (HighlightCurrentLine && CurrentLineColor.a() > 0 && CursorLine < Lines.size())
    {
        Context.fillRect({0, static_cast<float>(CursorLine) * LineH, FullWidth, LineH},
                         CurrentLineColor);
    }

    // 选区覆盖(中间行整行, 边缘行按缓存前缀测量).
    if (SelectionActive && SelectionColor.a() > 0)
    {
        ensureSelectionMetrics();
        auto const A = std::make_pair(SelectionAnchorLine, SelectionAnchorColumn);
        auto const B = std::make_pair(CursorLine, CursorColumn);
        auto const [Min, Max] = std::minmax(A, B);
        if (Min.first == Max.first)
        {
            Context.fillRect({SelectionStartX, static_cast<float>(Min.first) * LineH,
                              SelectionEndX - SelectionStartX, LineH}, SelectionColor);
        }
        else
        {
            Context.fillRect({SelectionStartX, static_cast<float>(Min.first) * LineH,
                              FullWidth - SelectionStartX, LineH}, SelectionColor);
            for (size_t L = Min.first + 1; L < Max.first; ++L)
            {
                Context.fillRect({0, static_cast<float>(L) * LineH, FullWidth, LineH},
                                 SelectionColor);
            }
            Context.fillRect({0, static_cast<float>(Max.first) * LineH,
                              SelectionEndX, LineH}, SelectionColor);
        }
    }

    // 查找命中行(简单行扫描缓存).
    if (HighlightAll && !SearchQuery.empty())
    {
        updateMatchCache();
        for (size_t L : MatchLineCache)
        {
            if (L < First || L >= First + Count)
            {
                continue;
            }
            Context.fillRect({0, static_cast<float>(L) * LineH, FullWidth, LineH},
                             HighlightColor);
        }
    }

    // 文本(单色简化渲染; 逐 token 着色后续里程碑).
    Engine->paint(Context);
    Context.popTransform();
    Context.popClip();

    // ---- 行号栏 ----
    if (ShowLineNumbers && GutterW > 0)
    {
        updateGutter();
        Context.pushClip({PaddingValue.L, 0, GutterW - 4.0f, B.H});
        Context.pushTransform(Transform{1, 0, 0, 1,
                                        PaddingValue.L + 4.0f,
                                        PaddingValue.T - ScrollOffset});
        GutterEngine->paint(Context);
        Context.popTransform();
        Context.popClip();
    }

    Context.popClip();

    // ---- 光标(聚焦时; 闪烁需 tick 驱动源, 当前静态绘制) ----
    if (isFocused() && Editable && !ReadOnly && CursorLine < Lines.size())
    {
        float const CX = ContentX - ScrollX + cursorPixelX();
        float const CY = PaddingValue.T + static_cast<float>(CursorLine) * LineH - ScrollOffset;
        if (CY >= PaddingValue.T - LineH && CY <= PaddingValue.T + ViewH &&
            CX >= ContentX - CursorWidth && CX <= ContentX + ViewW)
        {
            Context.fillRect({CX, CY, CursorWidth, LineH}, CursorColor);
        }
    }

    // ---- 滚动条(参照 ScrollBox 模式) ----
    if (!ShowScrollbar)
    {
        return;
    }
    Vec2f const Range = scrollRange();
    bool const ScrollsX = ScrollMode == EScrollMode::Horizontal || ScrollMode == EScrollMode::Both;
    bool const ScrollsY = ScrollMode == EScrollMode::Vertical || ScrollMode == EScrollMode::Both;
    Color const BarColor{0.5f, 0.5f, 0.55f, 0.8f};
    float const ContentH = static_cast<float>(Lines.size()) * LineH;
    if (ScrollsY && ContentH > ViewH)
    {
        float const Track = std::max(0.0f, ViewH - 4.0f);
        float const Thumb = std::max(16.0f, Track * ViewH / ContentH);
        float const MaxY = Track - Thumb;
        float const Y = 2.0f + (ScrollOffset / std::max(1e-3f, ContentH - ViewH)) * MaxY;
        float const X = B.W - ScrollbarThickness;
        Context.fillRoundedRect({X, Y, ScrollbarThickness, Thumb},
                                ScrollbarThickness * 0.5f, BarColor);
    }
    if (ScrollsX && Range.x() > 0)
    {
        float const Track = std::max(0.0f, ViewW - 4.0f);
        float const Thumb = std::max(16.0f, Track * ViewW / std::max(1e-3f, ContentWidth + 8.0f));
        float const MaxX = Track - Thumb;
        float const X = 2.0f + (ScrollX / std::max(1e-3f, Range.x())) * MaxX;
        float const Y = B.H - ScrollbarThickness;
        Context.fillRoundedRect({X, Y, Thumb, ScrollbarThickness},
                                ScrollbarThickness * 0.5f, BarColor);
    }
}

void EditorView::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::TextEdit;
    Node.Value = joinLines();
    if (ReadOnly || !Editable)
    {
        Node.States.push_back(EAccessibilityState::ReadOnly);
    }
}

// ============================ 输入 ==========================================

EventReply EditorView::onPointerWheel(UIPointerEvent const& Event, Point)
{
    if (!Scrollable)
    {
        return EventReplyUnhandled;
    }
    float const Dx = Event.ScrollX * ScrollStep;
    float const Dy = Event.ScrollY * ScrollStep;
    if (Dx == 0 && Dy == 0)
    {
        return EventReplyUnhandled;
    }
    bool const Consumed = applyScroll(Dx, Dy);
    return Consumed ? EventReplyHandled : EventReplyUnhandled;
}

EventReply EditorView::onPointerDown(UIPointerEvent const&, Point LocalPoint)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    // 点击定位光标(行 = 纵坐标; 列 = 横坐标/近似字符宽, 码点换算).
    float const LineH = naturalLineHeight();
    float const ContentX = PaddingValue.L + gutterWidth();
    size_t const LastLine = Lines.empty() ? 0 : Lines.size() - 1;
    size_t const Line = std::min(
        LastLine,
        static_cast<size_t>(std::max(0.0f, LocalPoint.y() - PaddingValue.T + ScrollOffset) /
                            std::max(1e-3f, LineH)));
    size_t Bytes = 0;
    if (!Lines.empty())
    {
        float const XInText = LocalPoint.x() - ContentX + ScrollX;
        size_t const Codepoints = static_cast<size_t>(std::max(0.0f, XInText) /
                                                      std::max(1e-3f, charWidth()));
        Bytes = columnCodepointToBytes(Line, Codepoints);
    }
    moveCursorTo(Line, Bytes, false);
    return EventReplyHandled;
}

EventReply EditorView::onkeydown(UIKeyEvent const& Event)
{
    if (!Event.Down)
    {
        return EventReplyUnhandled;
    }
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    bool const Ctrl = hasModifier(Event.Modifiers, EKeyModifier::Control);
    bool const Shift = hasModifier(Event.Modifiers, EKeyModifier::Shift);

    if (Ctrl)
    {
        switch (Event.Key)
        {
            case EKey::Z:
                if (UndoRedoEnabled)
                {
                    Shift ? redo() : undo();
                }
                return EventReplyHandled;
            case EKey::Y:
                if (UndoRedoEnabled)
                {
                    redo();
                }
                return EventReplyHandled;
            case EKey::A:
                selectAll();
                return EventReplyHandled;
            case EKey::C:
                if (SelectionActive)
                {
                    invokeWidgetHandler(*this, EWidgetEvent::Copy, Point{});
                }
                return EventReplyHandled;
            case EKey::S:
                invokeWidgetHandler(*this, EWidgetEvent::Save, Point{});
                return EventReplyHandled;
            case EKey::Home:
                moveCursorTo(0, 0, Shift);
                scrollToCursor();
                return EventReplyHandled;
            case EKey::End:
            {
                size_t const LastLine = Lines.empty() ? 0 : Lines.size() - 1;
                size_t const LastColumn = Lines.empty() ? 0 : Lines.back().size();
                moveCursorTo(LastLine, LastColumn, Shift);
                scrollToCursor();
                return EventReplyHandled;
            }
            default:
                return EventReplyUnhandled;
        }
    }
    if (!Editable || ReadOnly)
    {
        return EventReplyUnhandled;
    }
    switch (Event.Key)
    {
        case EKey::Backspace:
            pushUndoSnapshot();
            deleteBackward();
            notifyEdited();
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Delete:
            pushUndoSnapshot();
            deleteForward();
            notifyEdited();
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Left:
            moveCursorHorizontal(-1, Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Right:
            moveCursorHorizontal(+1, Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Up:
            moveCursorVertical(-1, Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Down:
            moveCursorVertical(+1, Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Home:
            moveCursorTo(CursorLine, 0, Shift);
            return EventReplyHandled;
        case EKey::End:
            moveCursorTo(CursorLine, Lines[CursorLine].size(), Shift);
            return EventReplyHandled;
        case EKey::PageUp:
            moveCursorVertical(-static_cast<int32_t>(visibleLineCount()), Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::PageDown:
            moveCursorVertical(+static_cast<int32_t>(visibleLineCount()), Shift);
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Return:
            splitLineAtCursor();
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Tab:
            Shift ? removeIndent() : insertIndent();
            scrollToCursor();
            return EventReplyHandled;
        case EKey::Escape:
            clearSelection();
            return EventReplyHandled;
        default:
            return EventReplyUnhandled;
    }
}

void EditorView::handleTextEvent(UITextEvent const& Event)
{
    if (!Editable || ReadOnly)
    {
        return;
    }
    // IME 组合: 组合更新/提交均先删除上一组合串再插入新文本(避免重复).
    if (Composing)
    {
        deleteRange(CompositionStartLine, CompositionStartColumn, CursorLine, CursorColumn);
        Composing = false;
    }
    if (Event.Editing)
    {
        CompositionStartLine = CursorLine;
        CompositionStartColumn = CursorColumn;
        Composing = true;
        insertText(Event.Text, /*BypassAutoPair*/ true);
    }
    else
    {
        insertText(Event.Text);
    }
}

void EditorView::deleteRange(size_t StartLine, size_t StartColumn, size_t EndLine, size_t EndColumn)
{
    if (Lines.empty())
    {
        return;
    }
    StartLine = std::min(StartLine, Lines.size() - 1);
    EndLine = std::min(EndLine, Lines.size() - 1);
    StartColumn = std::min(StartColumn, Lines[StartLine].size());
    EndColumn = std::min(EndColumn, Lines[EndLine].size());
    if (StartLine == EndLine)
    {
        if (EndColumn >= StartColumn)
        {
            Lines[StartLine].erase(StartColumn, EndColumn - StartColumn);
        }
    }
    else if (EndLine > StartLine)
    {
        std::string Tail = Lines[EndLine].substr(EndColumn);
        Lines[StartLine].erase(StartColumn);
        Lines[StartLine] += Tail;
        Lines.erase(Lines.begin() + static_cast<std::ptrdiff_t>(StartLine) + 1,
                    Lines.begin() + static_cast<std::ptrdiff_t>(EndLine) + 1);
    }
    CursorLine = StartLine;
    CursorColumn = StartColumn;
}

void EditorView::onFocusGained()
{
    if (SelectAllOnFocus)
    {
        selectAll();
    }
    invalidate(EInvalidationReason::Paint);
}

void EditorView::onFocusLost()
{
    invalidate(EInvalidationReason::Paint);
}

void EditorView::onInvalidateTextures()
{
    Engine->invalidateLayout();
    CursorEngine->invalidateLayout();
    GutterEngine->invalidateLayout();
    ProbeEngine->invalidateLayout();
    invalidate(EInvalidationReason::Paint);
}

// ============================ 设置 ==========================================

void EditorView::setReadOnly(bool Value)
{
    if (ReadOnly == Value)
    {
        return;
    }
    ReadOnly = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setModified(bool Value)
{
    if (Modified == Value)
    {
        return;
    }
    Modified = Value;
}

void EditorView::setMaxUndoStack(int32_t Value)
{
    MaxUndoStack = std::max(0, Value);
}

void EditorView::setCursorWidth(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("EditorView cursor width must be finite and positive");
    }
    CursorWidth = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setCursorColor(Color Value)
{
    if (CursorColor == Value)
    {
        return;
    }
    CursorColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setEditable(bool Value)
{
    if (Editable == Value)
    {
        return;
    }
    Editable = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setIndentSize(int32_t Value)
{
    IndentSize = std::max(1, Value);
}

void EditorView::setWordWrap(bool Value)
{
    if (WordWrap == Value)
    {
        return;
    }
    WordWrap = Value;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setFont(std::string Value)
{
    if (Font == Value)
    {
        return;
    }
    Font = std::move(Value);
    FontService& Service = FontService::self();
    if (Service.isInitialized() && !Font.empty())
    {
        Engine->setFont(Service.loadFont(Font));
    }
    else
    {
        Engine->setFont(FontHandle{});
    }
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setFontSize(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("EditorView font size must be finite and positive");
    }
    if (FontSize == Value)
    {
        return;
    }
    FontSize = Value;
    Engine->setFontSize(Value);
    NaturalLineHeight = 0.0f;   // 自然行高缓存作废
    CursorPixelXValid = false;
    SelectionRectValid = false;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setFontWeight(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("EditorView font weight must be finite and positive");
    }
    FontWeight = Value;
    // 当前排版引擎按回退链选择字体, 字重先存储(供后续字形选择接入).
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setShowLineNumbers(bool Value)
{
    if (ShowLineNumbers == Value)
    {
        return;
    }
    ShowLineNumbers = Value;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setShowGutter(bool Value)
{
    if (ShowGutter == Value)
    {
        return;
    }
    ShowGutter = Value;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setHighlightCurrentLine(bool Value)
{
    if (HighlightCurrentLine == Value)
    {
        return;
    }
    HighlightCurrentLine = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setBackgroundColor(Color Value)
{
    if (BackgroundColor == Value)
    {
        return;
    }
    BackgroundColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setFontColor(Color Value)
{
    if (FontColor == Value)
    {
        return;
    }
    FontColor = Value;
    Engine->setColor(Value);
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setPadding(Padding Value)
{
    if (PaddingValue == Value)
    {
        return;
    }
    PaddingValue = Value;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setScrollMode(EScrollMode Value)
{
    if (ScrollMode == Value)
    {
        return;
    }
    ScrollMode = Value;
    invalidate(EInvalidationReason::IVisual);
}

void EditorView::setShowScrollbar(bool Value)
{
    if (ShowScrollbar == Value)
    {
        return;
    }
    ShowScrollbar = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setScrollStep(float Value)
{
    ScrollStep = std::max(1.0f, Value);
}

void EditorView::setLanguage(std::string Value)
{
    if (Language == Value)
    {
        return;
    }
    Language = std::move(Value);
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setFoldedRanges(std::vector<EditorFoldedRange> Value)
{
    FoldedRanges = std::move(Value);
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setSearchQuery(std::string Value)
{
    if (SearchQuery == Value)
    {
        return;
    }
    SearchQuery = std::move(Value);
    MatchDirty = true;
    invalidate(EInvalidationReason::Paint);
    updateMatchCache();
    invokeWidgetHandler(*this, EWidgetEvent::SearchResult, Point{});
}

void EditorView::setSearchCaseSensitive(bool Value)
{
    if (SearchCaseSensitive == Value)
    {
        return;
    }
    SearchCaseSensitive = Value;
    MatchDirty = true;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setSearchWholeWord(bool Value)
{
    if (SearchWholeWord == Value)
    {
        return;
    }
    SearchWholeWord = Value;
    MatchDirty = true;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setHighlightAll(bool Value)
{
    if (HighlightAll == Value)
    {
        return;
    }
    HighlightAll = Value;
    invalidate(EInvalidationReason::Paint);
}

void EditorView::setCurrentMatchIndex(int32_t Value)
{
    Value = std::max(-1, Value);
    if (CurrentMatchIndex == Value)
    {
        return;
    }
    CurrentMatchIndex = Value;
    invalidate(EInvalidationReason::Paint);
}

} // namespace caelum::ui
