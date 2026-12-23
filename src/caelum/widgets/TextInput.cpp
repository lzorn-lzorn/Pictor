// TextInput.cpp — 输入框实现(UTF-8 字节缓冲 + 码点感知编辑 + IME + 掩码).

#include <caelum/widgets/TextInput.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <infra/string/Transcode.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace caelum::ui {

namespace {
using infra::unicode::impl::decodeCheckedUtf8;
using infra::unicode::EOnInvalid;
} // namespace

TextInput::TextInput()
{
    setAcceptEvents(true);
    setFocusable(true);
}

void TextInput::setValue(std::string Value)
{
    if (Buffer == Value)
    {
        return;
    }
    Buffer = std::move(Value);
    Cursor = Buffer.size();
    HasSelection = false;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    if (!Change.isEmpty())
    {
        Change(Buffer);
    }
}

void TextInput::setPlaceholder(std::string Value)
{
    if (Placeholder == Value)
    {
        return;
    }
    Placeholder = std::move(Value);
    invalidate(EInvalidationReason::Paint);
}

void TextInput::setMultiline(bool Value)
{
    if (Multiline == Value)
    {
        return;
    }
    Multiline = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextInput::setInputType(EInputType Value)
{
    if (InputType == Value)
    {
        return;
    }
    InputType = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextInput::setFontSize(float Value)
{
    if (FontSize == Value)
    {
        return;
    }
    FontSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextInput::setTextColor(Color Value)
{
    if (TextColor == Value)
    {
        return;
    }
    TextColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextInput::setBackgroundColor(Color Value)
{
    if (Background == Value)
    {
        return;
    }
    Background = Value;
    invalidate(EInvalidationReason::Paint);
}

void TextInput::setPadding(Padding Value)
{
    if (PaddingValue == Value)
    {
        return;
    }
    PaddingValue = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TextInput::setPreferredSize(Vec2f Value)
{
    if (PreferredSize == Value)
    {
        return;
    }
    PreferredSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

bool TextInput::validateCodepoint(char32_t Ch) const
{
    switch (InputType)
    {
        case EInputType::Number:
            return Ch >= U'0' && Ch <= U'9';
        case EInputType::Email:
            return Ch != U' ' && Ch != U'\t';
        default:
            return true;
    }
}

size_t TextInput::codepointCount(std::string_view Text) const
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

void TextInput::notifyChanged()
{
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    if (!Change.isEmpty())
    {
        Change(Buffer);
    }
    invokeWidgetHandler(*this, EWidgetEvent::Change, Point{});
}

void TextInput::insertText(std::string_view Text, bool BypassValidation)
{
    if (HasSelection)
    {
        size_t const Begin = std::min(Cursor, SelectionAnchor);
        size_t const End = std::max(Cursor, SelectionAnchor);
        Buffer.erase(Begin, End - Begin);
        Cursor = Begin;
        HasSelection = false;
    }
    // 逐码点校验/过滤.
    std::string Accepted;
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
        if (!BypassValidation && !validateCodepoint(Ch))
        {
            Offset += Units;
            continue;
        }
        if (!Multiline && (Ch == U'\n' || Ch == U'\r'))
        {
            Offset += Units;
            continue;
        }
        if (MaxLength > 0 && codepointCount(Buffer) >= static_cast<size_t>(MaxLength))
        {
            break;
        }
        Accepted.append(Text.data() + Offset, Units);
        Offset += Units;
    }
    if (Accepted.empty())
    {
        return;
    }
    Buffer.insert(Cursor, Accepted);
    Cursor += Accepted.size();
    notifyChanged();
}

void TextInput::deleteBackward()
{
    if (HasSelection)
    {
        size_t const Begin = std::min(Cursor, SelectionAnchor);
        size_t const End = std::max(Cursor, SelectionAnchor);
        Buffer.erase(Begin, End - Begin);
        Cursor = Begin;
        HasSelection = false;
        notifyChanged();
        return;
    }
    if (Cursor == 0)
    {
        return;
    }
    // 回退一个码点(最多 4 字节).
    size_t Start = Cursor;
    while (Start > 0 && Cursor - Start < 4)
    {
        char32_t Ch;
        uint32_t Units;
        if (decodeCheckedUtf8(Buffer.data() + Start - 1, Cursor - (Start - 1),
                              EOnInvalid::Replace, &Ch, &Units))
        {
            if (Start - 1 + Units == Cursor)
            {
                Buffer.erase(Start - 1, Units);
                Cursor = Start - 1;
                notifyChanged();
                return;
            }
        }
        --Start;
    }
    // 退化: 删一个字节.
    Buffer.erase(Cursor - 1, 1);
    --Cursor;
    notifyChanged();
}

void TextInput::deleteForward()
{
    if (HasSelection)
    {
        deleteBackward();
        return;
    }
    if (Cursor >= Buffer.size())
    {
        return;
    }
    char32_t Ch;
    uint32_t Units;
    if (decodeCheckedUtf8(Buffer.data() + Cursor, Buffer.size() - Cursor,
                          EOnInvalid::Replace, &Ch, &Units))
    {
        Buffer.erase(Cursor, Units);
    }
    else
    {
        Buffer.erase(Cursor, 1);
    }
    notifyChanged();
}

void TextInput::moveCursor(int32_t Direction)
{
    if (Direction < 0 && Cursor > 0)
    {
        size_t Start = Cursor;
        while (Start > 0 && Cursor - Start < 4)
        {
            char32_t Ch;
            uint32_t Units;
            if (decodeCheckedUtf8(Buffer.data() + Start - 1, Cursor - (Start - 1),
                                  EOnInvalid::Replace, &Ch, &Units) &&
                Start - 1 + Units == Cursor)
            {
                Cursor = Start - 1;
                return;
            }
            --Start;
        }
        --Cursor;
        return;
    }
    if (Direction > 0 && Cursor < Buffer.size())
    {
        char32_t Ch;
        uint32_t Units;
        if (decodeCheckedUtf8(Buffer.data() + Cursor, Buffer.size() - Cursor,
                              EOnInvalid::Replace, &Ch, &Units))
        {
            Cursor += Units;
        }
        else
        {
            ++Cursor;
        }
    }
}

void TextInput::handleTextEvent(UITextEvent const& Event)
{
    if (!Editable)
    {
        return;
    }
    // IME 组合: 组合更新/提交均先删除上一组合串再插入新文本
    // (旧实现直插导致组合更新重复文本 —— C 类修复).
    if (Composing)
    {
        Buffer.erase(CompositionStart, Cursor - CompositionStart);
        Cursor = CompositionStart;
        Composing = false;
    }
    if (Event.Editing)
    {
        CompositionStart = Cursor;
        Composing = true;
        insertText(Event.Text, /*BypassValidation*/ true);   // 组合串不经过滤
    }
    else
    {
        insertText(Event.Text);
    }
}

void TextInput::selectAll()
{
    SelectionAnchor = 0;
    Cursor = Buffer.size();
    HasSelection = !Buffer.empty();
    invalidate(EInvalidationReason::Paint);
}

void TextInput::clearSelection() noexcept
{
    HasSelection = false;
    invalidate(EInvalidationReason::Paint);
}

std::string TextInput::displayText() const
{
    if (InputType != EInputType::Password || Buffer.empty())
    {
        return Buffer;
    }
    // U+2022 圆点(•)的 UTF-8 字节序列; 按码点数重复拼接(密码遮蔽, 每码点一圆点).
    static constexpr std::string_view Bullet = "\xE2\x80\xA2";
    size_t const Count = codepointCount(Buffer);
    std::string Out;
    Out.reserve(Count * Bullet.size());
    for (size_t I = 0; I < Count; ++I)
    {
        Out.append(Bullet);
    }
    return Out;
}

Vec2f TextInput::onMeasure(MeasureConstraints) const
{
    auto Engine = FontService::self().createTextLayoutEngine();
    Engine->setFontSize(FontSize);
    if (!Buffer.empty())
    {
        Engine->setText(displayText());
    }
    Vec2f const TextSize = Engine->measure();
    return {std::max(PreferredSize.x(), TextSize.x() + PaddingValue.horizontal()),
            std::max(PreferredSize.y(), TextSize.y() + PaddingValue.vertical())};
}

void TextInput::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    if (Background.a() > 0)
    {
        Context.fillRoundedRect({0, 0, B.W, B.H}, 6.0f, Background);
    }
    Color const FrameColor = isFocused() ? Color{0.25f, 0.63f, 1.0f, 1} : Color{0.4f, 0.4f, 0.45f, 1};
    Context.strokeRoundedRect({0, 0, B.W, B.H}, 6.0f, FrameColor, isFocused() ? 2.0f : 1.0f);
    std::string const Shown = Buffer.empty() ? Placeholder : displayText();
    if (Shown.empty())
    {
        return;
    }
    auto Engine = FontService::self().createTextLayoutEngine();
    Engine->setFontSize(FontSize);
    Engine->setText(Shown);
    Engine->setColor(Buffer.empty() ? PlaceholderColor : TextColor);
    Engine->setMaxWidth(std::max(0.0f, B.W - PaddingValue.horizontal()));
    Context.pushClip({0, 0, B.W, B.H});
    Context.pushTransform(Transform{1, 0, 0, 1, PaddingValue.L, PaddingValue.T});
    Engine->paint(Context);
    Context.popTransform();
    Context.popClip();
    // 光标(简化: 行尾块状; 完整光标排版随 EditorView).
    if (isFocused() && Editable && !HasSelection)
    {
        float const CursorX = PaddingValue.L + std::min(Engine->measure().x(), B.W - PaddingValue.horizontal());
        Context.fillRect({CursorX, PaddingValue.T, 2.0f, FontSize * 1.2f}, TextColor);
    }
}

void TextInput::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::TextEdit;
    Node.Value = Buffer;
}

EventReply TextInput::onPointerDown(UIPointerEvent const&, Point)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    clearSelection();
    return EventReplyHandled;
}

EventReply TextInput::onkeydown(UIKeyEvent const& Event)
{
    if (!isEffectivelyEnabled() || !Editable)
    {
        return EventReplyUnhandled;
    }
    if (!Event.Down)
    {
        return EventReplyUnhandled;
    }
    switch (Event.Key)
    {
        case EKey::Backspace:
            deleteBackward();
            return EventReplyHandled;
        case EKey::Delete:
            deleteForward();
            return EventReplyHandled;
        case EKey::Left:
            if (HasSelection)
            {
                Cursor = std::min(Cursor, SelectionAnchor);
                clearSelection();
            }
            else
            {
                moveCursor(-1);
            }
            return EventReplyHandled;
        case EKey::Right:
            if (HasSelection)
            {
                Cursor = std::max(Cursor, SelectionAnchor);
                clearSelection();
            }
            else
            {
                moveCursor(+1);
            }
            return EventReplyHandled;
        case EKey::Home:
            Cursor = 0;
            clearSelection();
            return EventReplyHandled;
        case EKey::End:
            Cursor = Buffer.size();
            clearSelection();
            return EventReplyHandled;
        case EKey::A:
            if (hasModifier(Event.Modifiers, EKeyModifier::Control))
            {
                selectAll();
                return EventReplyHandled;
            }
            return EventReplyUnhandled;
        case EKey::Return:
            if (!Multiline && !Submit.isEmpty())
            {
                Submit(Buffer);
                invokeWidgetHandler(*this, EWidgetEvent::Submit, Point{});
                return EventReplyHandled;
            }
            return EventReplyUnhandled;
        default:
            return EventReplyUnhandled;
    }
}

void TextInput::onFocusGained()
{
    if (SelectAllOnFocus)
    {
        selectAll();
    }
    invalidate(EInvalidationReason::Paint);
}

void TextInput::onFocusLost()
{
    invalidate(EInvalidationReason::Paint);
}

} // namespace caelum::ui
