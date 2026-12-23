// ComboBox.cpp — 下拉框实现(按钮面 + 树内弹出列表).

#include <caelum/widgets/ComboBox.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/TextWidget.hpp>
#include <infra/string/Transcode.hpp>

#include <algorithm>
#include <unordered_set>

namespace caelum::ui {

ComboBox::ComboBox()
{
    setAcceptEvents(true);
    setFocusable(true);
}

void ComboBox::setOptions(std::vector<ComboOption> Options)
{
    this->Options = std::move(Options);
    rebuildPopup();
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void ComboBox::setSelected(std::vector<std::string> Values)
{
    if (!Multi && Values.size() > 1)
    {
        Values.resize(1);
    }
    Selected = std::move(Values);
    invalidate(EInvalidationReason::Paint);
}

void ComboBox::setPlaceholder(std::string Value)
{
    Placeholder = std::move(Value);
    invalidate(EInvalidationReason::Paint);
}

void ComboBox::setOpen(bool Value)
{
    if (Open == Value)
    {
        return;
    }
    Open = Value;
    if (Open)
    {
        setSearchText({});   // 打开时清空搜索
        // 焦点由路由层在按下时授予(isFocusable); 失焦即收起(点外关闭语义).
    }
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void ComboBox::setSearchText(std::string Value)
{
    if (SearchText == Value)
    {
        return;
    }
    SearchText = std::move(Value);
    rebuildPopup();
    invalidate(EInvalidationReason::Paint);
}

std::vector<ComboOption const*> ComboBox::filteredOptions() const
{
    FilteredScratch.clear();
    for (ComboOption const& Option : Options)
    {
        if (SearchText.empty() ||
            Option.Label.find(SearchText) != std::string::npos)
        {
            FilteredScratch.push_back(&Option);
        }
    }
    return FilteredScratch;
}

void ComboBox::handleTextEvent(UITextEvent const& Event)
{
    if (!Open || !Searchable || Event.Editing)
    {
        return;
    }
    setSearchText(SearchText + std::string(Event.Text));
}

bool ComboBox::wantsKeyForText(UIKeyEvent const& Event) const
{
    return Open && Searchable && (Event.Key == EKey::Backspace || Event.Key == EKey::Space ||
                                  Event.Key == EKey::Return);
}

std::string ComboBox::displayText() const
{
    if (Selected.empty())
    {
        return Placeholder;
    }
    std::string Out;
    for (size_t I = 0; I < Selected.size(); ++I)
    {
        bool Found = false;
        for (ComboOption const& Option : Options)
        {
            if (Option.Value == Selected[I])
            {
                if (I > 0)
                {
                    Out += ", ";
                }
                Out += Option.Label;
                Found = true;
                break;
            }
        }
        if (!Found && I > 0)
        {
            Out += ", ";
        }
    }
    return Out;
}

std::vector<std::string> ComboBox::validateStructure()
{
    std::vector<std::string> Errors;
    std::unordered_set<std::string> Values;
    for (ComboOption const& Option : Options)
    {
        if (!Values.insert(Option.Value).second)
        {
            Errors.push_back("combobox: option value 重复(\"" + Option.Value + "\")");
        }
    }
    for (std::string const& Value : Selected)
    {
        if (!Values.contains(Value))
        {
            Errors.push_back("combobox: selected 值不属于 options(\"" + Value + "\")");
        }
    }
    return Errors;
}

void ComboBox::rebuildPopup()
{
    if (!Open)
    {
        Popup.reset();
        return;
    }
    auto Box = std::make_unique<VerticalBox>();
    Box->setSpacing(0);
    int32_t Count = 0;
    for (ComboOption const* Option : filteredOptions())
    {
        if (MaxVisibleItems > 0 && Count++ >= MaxVisibleItems)
        {
            break;
        }
        auto Row = std::make_unique<TextWidget>(Option->Label);
        Row->setFontSize(14.0f);
        Row->setColor({0.9f, 0.92f, 0.95f, 1});
        Box->addChild(std::move(Row));
    }
    Popup = std::move(Box);
}

void ComboBox::ensurePopup()
{
    if (Open && !Popup)
    {
        rebuildPopup();
    }
}

Vec2f ComboBox::onMeasure(MeasureConstraints Constraints) const
{
    (void)Constraints;
    return {200.0f, RowHeight};
}

void ComboBox::onArrange(Rect)
{
    // 弹出面板排布在按钮下方.
    ensurePopup();
    if (Popup && Open)
    {
        Rect const B = bounds();
        auto const Filtered = filteredOptions();
        int32_t const Count = std::min<int32_t>(MaxVisibleItems,
                                                static_cast<int32_t>(Filtered.size()));
        float const PopupH = RowHeight * static_cast<float>(std::max(1, Count));
        Popup->arrange({0, B.H, B.W, PopupH});
    }
}

void ComboBox::arrangeChildren(Rect)
{
    // 弹出面板已在 onArrange 排布; 无常规子控件.
}

void ComboBox::paintChildren(PaintContext& Context) const
{
    if (Popup && Open)
    {
        Popup->paint(Context);
    }
}

Widget const* ComboBox::hitTestChildren(Point Position) const
{
    if (Popup && Open)
    {
        Point const Local{Position.x() - Popup->bounds().X, Position.y() - Popup->bounds().Y};
        return Popup->hitTest(Local);
    }
    return nullptr;
}

void ComboBox::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    Context.fillRoundedRect({0, 0, B.W, B.H}, 6.0f, {0.15f, 0.15f, 0.2f, 1});
    Context.strokeRoundedRect({0, 0, B.W, B.H}, 6.0f, {0.4f, 0.4f, 0.45f, 1}, 1.0f);
    // 显示文本.
    auto Engine = FontService::self().createTextLayoutEngine();
    Engine->setText(displayText());
    Engine->setFontSize(14.0f);
    Engine->setColor({0.9f, 0.92f, 0.95f, 1});
    Engine->setMaxWidth(std::max(0.0f, B.W - 30.0f));
    Context.pushTransform(Transform{1, 0, 0, 1, 10.0f, (B.H - Engine->measure().y()) * 0.5f});
    Engine->paint(Context);
    Context.popTransform();
    // 下拉箭头.
    Point const Arrow[3] = {{B.W - 20.0f, B.H * 0.38f}, {B.W - 12.0f, B.H * 0.38f},
                            {B.W - 16.0f, B.H * 0.56f}};
    Context.fillPath(Arrow, {0.7f, 0.7f, 0.75f, 1});
    // 弹出背景.
    if (Popup && Open)
    {
        Rect const P = Popup->bounds();
        Context.fillRect({P.X, P.Y, P.W, P.H}, {0.12f, 0.12f, 0.16f, 1});
        Context.strokeRect({P.X, P.Y, P.W, P.H}, {0.4f, 0.4f, 0.45f, 1}, 1.0f);
    }
}

EventReply ComboBox::onPointerClicked(UIPointerEvent const&, Point LocalPoint)
{
    // 点按钮面: 切换弹出; 点弹出行: 选中.
    if (Popup && Open)
    {
        Rect const P = Popup->bounds();
        if (LocalPoint.y() >= P.Y)
        {
            auto const Filtered = filteredOptions();
            int32_t const Row = static_cast<int32_t>((LocalPoint.y() - P.Y) / RowHeight);
            if (Row >= 0 && Row < static_cast<int32_t>(Filtered.size()))
            {
                std::string const& Value = Filtered[static_cast<size_t>(Row)]->Value;
                if (Multi)
                {
                    auto It = std::find(Selected.begin(), Selected.end(), Value);
                    if (It != Selected.end())
                    {
                        Selected.erase(It);
                    }
                    else
                    {
                        Selected.push_back(Value);
                    }
                }
                else
                {
                    Selected = {Value};
                    setOpen(false);
                }
                invokeWidgetHandler(*this, EWidgetEvent::Change, LocalPoint);
                invalidate(EInvalidationReason::Paint);
                return EventReplyHandled;
            }
        }
    }
    setOpen(!Open);
    return EventReplyHandled;
}

EventReply ComboBox::onkeydown(UIKeyEvent const& Event)
{
    if (!Open)
    {
        return EventReplyUnhandled;
    }
    if (Event.Key == EKey::Escape)
    {
        setOpen(false);
        return EventReplyHandled;
    }
    if (Searchable && Event.Down)
    {
        if (Event.Key == EKey::Backspace && !SearchText.empty())
        {
            // 按码点退格(UTF-8).
            size_t Start = SearchText.size();
            while (Start > 0 && SearchText.size() - Start < 4)
            {
                char32_t Ch;
                uint32_t Units;
                if (infra::unicode::impl::decodeCheckedUtf8(
                        SearchText.data() + Start - 1, SearchText.size() - (Start - 1),
                        infra::unicode::EOnInvalid::Replace, &Ch, &Units) &&
                    Start - 1 + Units == SearchText.size())
                {
                    SearchText.erase(Start - 1);
                    rebuildPopup();
                    invalidate(EInvalidationReason::Paint);
                    return EventReplyHandled;
                }
                --Start;
            }
            SearchText.pop_back();
            rebuildPopup();
            invalidate(EInvalidationReason::Paint);
            return EventReplyHandled;
        }
    }
    return EventReplyUnhandled;
}

void ComboBox::onFocusLost()
{
    if (Open)
    {
        setOpen(false);   // 点外/焦点转移即收起
    }
}

} // namespace caelum::ui
