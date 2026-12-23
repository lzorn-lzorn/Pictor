// Hyperlink.cpp — 超链接实现(链接色 + 下划线 + 点击).

#include <caelum/widgets/Hyperlink.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>

#include <algorithm>

namespace caelum::ui {

Hyperlink::Hyperlink()
{
    setAcceptEvents(true);
    TextWidget::setColor(LinkColor);
}

void Hyperlink::setUrl(std::string Value)
{
    if (Url == Value)
    {
        return;
    }
    Url = std::move(Value);
    Visited = false;
    invalidate(EInvalidationReason::Paint);
}

void Hyperlink::setUnderline(bool Value)
{
    if (Underline == Value)
    {
        return;
    }
    Underline = Value;
    invalidate(EInvalidationReason::Paint);
}

void Hyperlink::setColor(Color Value)
{
    if (LinkColor == Value)
    {
        return;
    }
    LinkColor = Value;
    if (!isHovered() && !Visited)
    {
        TextWidget::setColor(Value);
    }
}

void Hyperlink::setHoverColor(Color Value)
{
    if (HoverColor == Value)
    {
        return;
    }
    HoverColor = Value;
    if (isHovered())
    {
        TextWidget::setColor(Value);
    }
}

void Hyperlink::setVisitedColor(Color Value)
{
    if (VisitedColor == Value)
    {
        return;
    }
    VisitedColor = Value;
    if (Visited)
    {
        TextWidget::setColor(Value);
    }
}

void Hyperlink::onStateChanged(EWidgetState OldState, EWidgetState NewState)
{
    TextWidget::onStateChanged(OldState, NewState);
    bool const Hovered = hasState(NewState, EWidgetState::Hovered);
    bool const WasHovered = hasState(OldState, EWidgetState::Hovered);
    if (Hovered != WasHovered)
    {
        TextWidget::setColor(Hovered ? HoverColor : (Visited ? VisitedColor : LinkColor));
    }
}

void Hyperlink::onPaint(PaintContext& Context) const
{
    TextWidget::onPaint(Context);
    if (Underline)
    {
        // 下划线: 文本底部(按实际文本高度定位, 而非控件底部).
        Rect const B = bounds();
        float TextHeight = B.H;
        if (!text().empty())
        {
            auto Engine = FontService::self().createTextLayoutEngine();
            Engine->setText(text());
            Engine->setFontSize(fontSize());
            TextHeight = Engine->measure().y();
        }
        Color const Line = isHovered() ? HoverColor : (Visited ? VisitedColor : LinkColor);
        Context.fillRect({0, std::min(B.H, TextHeight + 2.0f) - 2.0f, B.W, 1.5f}, Line);
    }
}

void Hyperlink::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::StaticText;
    Node.Name = text();
}

EventReply Hyperlink::onPointerClicked(UIPointerEvent const&, Point)
{
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    Visited = true;
    TextWidget::setColor(VisitedColor);
    invalidate(EInvalidationReason::Paint);
    if (!Click.isEmpty())
    {
        Click();
    }
    // 未注册处理器时经平台 URL 服务打开(URL 服务接入后生效; 此处仅记录).
    return EventReplyHandled;
}

} // namespace caelum::ui
