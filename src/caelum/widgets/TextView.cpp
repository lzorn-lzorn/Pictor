// TextView.cpp — 只读长文本视图实现(整段排版 + 平移滚动 + 自绘滚动条).

#include <caelum/widgets/TextView.hpp>

#include <caelum/Error.hpp>
#include <caelum/FontService.hpp>
#include <caelum/PaintContext.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/widgets/ImageAsset.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

TextView::TextView()
    : Engine(FontService::self().createTextLayoutEngine()),
      ProbeEngine(FontService::self().createTextLayoutEngine())
{
    setAcceptEvents(true);
    setFocusable(true);
}

void TextView::setText(std::string Value)
{
    if (Text == Value)
    {
        return;
    }
    Text = std::move(Value);
    Engine->setText(Text);
    MatchDirty = true;
    InitialScrollApplied = false;
    AutoScrollPending = AutoScrollToEnd;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void TextView::ensureDocumentLoaded()
{
    if (SourceTried || TextSource.empty() || !Text.empty())
    {
        return;
    }
    SourceTried = true;
    // 惰性加载 text-source(规格: 长文本按需加载; 候选路径与图片资产同规则).
    std::string ActualEncoding;
    std::string Content = loadTextFileAsset(TextSource, Encoding, &ActualEncoding);
    if (!Content.empty())
    {
        setText(std::move(Content));
    }
    else
    {
        invokeWidgetHandler(*this, EWidgetEvent::Error, Point{});
    }
}

void TextView::setSelectable(bool Value)
{
    if (Selectable == Value)
    {
        return;
    }
    Selectable = Value;
    setFocusable(Value);
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

void TextView::setWordWrap(bool Value)
{
    if (WordWrap == Value)
    {
        return;
    }
    WordWrap = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextView::setOverflow(EOverflowMode Value)
{
    if (Overflow == Value)
    {
        return;
    }
    Overflow = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setHorizontalAlignment(ETextHAlign Value)
{
    if (HAlign == Value)
    {
        return;
    }
    HAlign = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setVerticalAlignment(ETextVAlign Value)
{
    if (VAlign == Value)
    {
        return;
    }
    VAlign = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setMaxLines(int32_t Value)
{
    Value = std::max(0, Value);
    if (MaxLines == Value)
    {
        return;
    }
    MaxLines = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextView::setScrollMode(EScrollMode Value)
{
    if (ScrollMode == Value)
    {
        return;
    }
    ScrollMode = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextView::setShowScrollbar(bool Value)
{
    if (ShowScrollbar == Value)
    {
        return;
    }
    ShowScrollbar = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setScrollbarPosition(EScrollbarPosition Value)
{
    if (ScrollbarPosition == Value)
    {
        return;
    }
    ScrollbarPosition = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setScrollStep(float Value)
{
    ScrollStep = std::max(1.0f, Value);
}

void TextView::setScrollOffset(Vec2f Value)
{
    scrollTo(Value);
}

void TextView::scrollTo(Vec2f Value)
{
    Vec2f const Range = scrollRange();
    Vec2f const Clamped{std::clamp(Value.x(), 0.0f, Range.x()),
                        std::clamp(Value.y(), 0.0f, Range.y())};
    if (ScrollOffset == Clamped)
    {
        return;
    }
    ScrollOffset = Clamped;
    invalidate(EInvalidationReason::IVisual);
    invokeWidgetHandler(*this, EWidgetEvent::Scroll, Point{});
}

void TextView::scrollToBottom()
{
    scrollTo({ScrollOffset.x(), scrollRange().y()});
}

void TextView::setFont(std::string Value)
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

void TextView::setFontSize(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("TextView font size must be finite and positive");
    }
    if (FontSize == Value)
    {
        return;
    }
    FontSize = Value;
    Engine->setFontSize(Value);
    NaturalLineHeight = 0.0f;   // 自然行高缓存作废
    invalidate(EInvalidationReason::IVisual);
}

void TextView::setFontWeight(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("TextView font weight must be finite and positive");
    }
    FontWeight = Value;
    // 当前排版引擎按回退链选择字体, 字重先存储(供后续字形选择接入).
    invalidate(EInvalidationReason::Paint);
}

void TextView::setFontColor(Color Value)
{
    if (FontColor == Value)
    {
        return;
    }
    FontColor = Value;
    Engine->setColor(Value);
    invalidate(EInvalidationReason::Paint);
}

void TextView::setBackgroundColor(Color Value)
{
    if (BackgroundColor == Value)
    {
        return;
    }
    BackgroundColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setPadding(Padding Value)
{
    if (PaddingValue == Value)
    {
        return;
    }
    PaddingValue = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextView::setSearchQuery(std::string Value)
{
    if (SearchQuery == Value)
    {
        return;
    }
    SearchQuery = std::move(Value);
    MatchDirty = true;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setHighlightAll(bool Value)
{
    if (HighlightAll == Value)
    {
        return;
    }
    HighlightAll = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextView::setCurrentMatchIndex(int32_t Value)
{
    Value = std::max(-1, Value);
    if (CurrentMatchIndex == Value)
    {
        return;
    }
    CurrentMatchIndex = Value;
    invalidate(EInvalidationReason::Paint);
}

size_t TextView::matchCount() const
{
    return matchLines().size();
}

float TextView::naturalLineHeight() const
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

std::vector<size_t> const& TextView::matchLines() const
{
    if (!MatchDirty)
    {
        return MatchLineCache;
    }
    MatchLineCache.clear();
    if (!SearchQuery.empty())
    {
        // 简单行扫描: 逐逻辑行 find(不切行拷贝, 冷路径一次建缓存).
        size_t LineIndex = 0;
        size_t Offset = 0;
        while (Offset <= Text.size())
        {
            size_t const End = Text.find('\n', Offset);
            size_t const LineEnd = End == std::string::npos ? Text.size() : End;
            size_t const Hit = Text.find(SearchQuery, Offset);
            if (Hit != std::string::npos && Hit < LineEnd)
            {
                MatchLineCache.push_back(LineIndex);
            }
            ++LineIndex;
            if (End == std::string::npos)
            {
                break;
            }
            Offset = End + 1;
        }
    }
    MatchDirty = false;
    return MatchLineCache;
}

Vec2f TextView::contentSize() const
{
    return CachedContent;
}

Vec2f TextView::scrollRange() const
{
    Rect const B = bounds();
    float const ViewW = std::max(0.0f, B.W - PaddingValue.horizontal());
    float const ViewH = std::max(0.0f, B.H - PaddingValue.vertical());
    return {std::max(0.0f, CachedContent.x() - ViewW),
            std::max(0.0f, CachedContent.y() - ViewH)};
}

bool TextView::applyScroll(float Dx, float Dy)
{
    if (!Scrollable)
    {
        return false;
    }
    bool const ScrollsX = ScrollMode == EScrollMode::Horizontal || ScrollMode == EScrollMode::Both;
    bool const ScrollsY = ScrollMode == EScrollMode::Vertical || ScrollMode == EScrollMode::Both;
    Vec2f const Range = scrollRange();
    Vec2f NewOffset = ScrollOffset;
    bool AtEdge = true;
    if (ScrollsX && Dx != 0)
    {
        NewOffset.x() = std::clamp(ScrollOffset.x() + Dx, 0.0f, Range.x());
        AtEdge = AtEdge && (NewOffset.x() == ScrollOffset.x());
    }
    if (ScrollsY && Dy != 0)
    {
        NewOffset.y() = std::clamp(ScrollOffset.y() + Dy, 0.0f, Range.y());
        AtEdge = AtEdge && (NewOffset.y() == ScrollOffset.y());
    }
    if (NewOffset != ScrollOffset)
    {
        ScrollOffset = NewOffset;
        invalidate(EInvalidationReason::IVisual);
        invokeWidgetHandler(*this, EWidgetEvent::Scroll, Point{});
        return true;
    }
    return !AtEdge;
}

Vec2f TextView::onMeasure(MeasureConstraints Constraints) const
{
    float const WrapWidth = WordWrap
        ? std::max(0.0f, Constraints.MaxW - PaddingValue.horizontal())
        : 0.0f;
    Engine->setMaxWidth(WrapWidth);
    Vec2f TextSize = Engine->measure();
    if (MaxLines > 0)
    {
        TextSize.y() = std::min(TextSize.y(), static_cast<float>(MaxLines) * naturalLineHeight());
    }
    return {TextSize.x() + PaddingValue.horizontal(), TextSize.y() + PaddingValue.vertical()};
}

void TextView::onArrange(Rect)
{
    Rect const B = bounds();
    float const WrapWidth = WordWrap
        ? std::max(0.0f, B.W - PaddingValue.horizontal())
        : 0.0f;
    Engine->setMaxWidth(WrapWidth);
    Vec2f TextSize = Engine->measure();
    if (MaxLines > 0)
    {
        TextSize.y() = std::min(TextSize.y(), static_cast<float>(MaxLines) * naturalLineHeight());
    }
    CachedContent = TextSize;

    // 内容/视口变化后夹取偏移; 初始滚动行与自动滚底各应用一次.
    Vec2f const Range = scrollRange();
    ScrollOffset = {std::clamp(ScrollOffset.x(), 0.0f, Range.x()),
                    std::clamp(ScrollOffset.y(), 0.0f, Range.y())};
    if (!InitialScrollApplied && InitialScrollLine > 0)
    {
        ScrollOffset.y() = std::clamp(static_cast<float>(InitialScrollLine) * naturalLineHeight(),
                                      0.0f, Range.y());
        InitialScrollApplied = true;
    }
    if (AutoScrollPending)
    {
        ScrollOffset.y() = Range.y();
        AutoScrollPending = false;
    }
    if (!ReadyFired)
    {
        ReadyFired = true;
        invokeWidgetHandler(*this, EWidgetEvent::Ready, Point{});
    }
}

void TextView::onPaint(PaintContext& Context) const
{
    const_cast<TextView*>(this)->ensureDocumentLoaded();   // text-source 惰性加载
    Rect const B = bounds();
    if (BackgroundColor.a() > 0)
    {
        Context.fillRect({0, 0, B.W, B.H}, BackgroundColor);
    }
    Context.pushClip({0, 0, B.W, B.H});

    // 查找命中行高亮(简单行扫描; 行高 = 自然行高, 换行激活时与视觉行
    // 不完全对齐, 属已知近似).
    if (HighlightAll && !SearchQuery.empty())
    {
        std::vector<size_t> const& Matches = matchLines();
        if (!Matches.empty())
        {
            float const LineH = naturalLineHeight();
            float const ViewH = std::max(0.0f, B.H - PaddingValue.vertical());
            size_t const First = static_cast<size_t>(
                std::max(0.0f, ScrollOffset.y()) / std::max(1e-3f, LineH));
            size_t const Count = static_cast<size_t>(std::ceil(ViewH / std::max(1e-3f, LineH))) + 1;
            for (size_t Line : Matches)
            {
                if (Line < First || Line >= First + Count)
                {
                    continue;
                }
                float const Y = PaddingValue.T + static_cast<float>(Line) * LineH - ScrollOffset.y();
                Context.fillRect({0, Y, B.W, LineH}, HighlightColor);
            }
        }
    }

    // 文本(平移滚动; 排版已由引擎惰性化, 滚动不触发重建).
    Context.pushTransform(Transform{1, 0, 0, 1,
                                    PaddingValue.L - ScrollOffset.x(),
                                    PaddingValue.T - ScrollOffset.y()});
    Engine->paint(Context);
    Context.popTransform();
    Context.popClip();

    // 滚动条(参照 ScrollBox: 内容/视口比例计算 thumb).
    if (!ShowScrollbar)
    {
        return;
    }
    Vec2f const Content = CachedContent;
    float const ViewW = std::max(0.0f, B.W - PaddingValue.horizontal());
    float const ViewH = std::max(0.0f, B.H - PaddingValue.vertical());
    bool const ScrollsX = ScrollMode == EScrollMode::Horizontal || ScrollMode == EScrollMode::Both;
    bool const ScrollsY = ScrollMode == EScrollMode::Vertical || ScrollMode == EScrollMode::Both;
    Color const BarColor{0.5f, 0.5f, 0.55f, 0.8f};
    if (ScrollsY && Content.y() > ViewH)
    {
        float const Track = std::max(0.0f, ViewH - 4.0f);
        float const Thumb = std::max(16.0f, Track * ViewH / Content.y());
        float const MaxY = Track - Thumb;
        float const Y = 2.0f + (ScrollOffset.y() / std::max(1e-3f, Content.y() - ViewH)) * MaxY;
        float const X = ScrollbarPosition == EScrollbarPosition::Right
            ? B.W - ScrollbarThickness : PaddingValue.L;
        Context.fillRoundedRect({X, Y, ScrollbarThickness, Thumb},
                                ScrollbarThickness * 0.5f, BarColor);
    }
    if (ScrollsX && Content.x() > ViewW)
    {
        float const Track = std::max(0.0f, ViewW - 4.0f);
        float const Thumb = std::max(16.0f, Track * ViewW / Content.x());
        float const MaxX = Track - Thumb;
        float const X = 2.0f + (ScrollOffset.x() / std::max(1e-3f, Content.x() - ViewW)) * MaxX;
        float const Y = B.H - ScrollbarThickness;
        Context.fillRoundedRect({X, Y, Thumb, ScrollbarThickness},
                                ScrollbarThickness * 0.5f, BarColor);
    }
}

void TextView::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::StaticText;
    Node.Value = Text;
    if (!Selectable)
    {
        Node.States.push_back(EAccessibilityState::ReadOnly);
    }
}

EventReply TextView::onPointerWheel(UIPointerEvent const& Event, Point)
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
    // 未到底时消费(阻止外层滚动), 到底时放行(滚轮链式冒泡).
    return Consumed ? EventReplyHandled : EventReplyUnhandled;
}

EventReply TextView::onPointerDown(UIPointerEvent const&, Point)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    return EventReplyHandled;
}

void TextView::onInvalidateTextures()
{
    Engine->invalidateLayout();
    ProbeEngine->invalidateLayout();
    invalidate(EInvalidationReason::Paint);
}

} // namespace caelum::ui
