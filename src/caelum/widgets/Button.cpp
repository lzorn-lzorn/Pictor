// Button.cpp — 参考实现 ButtonWidget.cpp 的收编 + 状态位升级.

#include <caelum/widgets/Button.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/widgets/FlexibleBox.hpp>
#include <caelum/widgets/ImageWidget.hpp>
#include <caelum/widgets/TextWidget.hpp>

#include <caelum/Error.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace caelum::ui {

namespace {

Vec2f paddingSize(Padding Insets)
{
    return {Insets.L + Insets.R, Insets.T + Insets.B};
}

Vec2f subtractPadding(Vec2f Size, Padding Insets)
{
    const Vec2f Total = paddingSize(Insets);
    return {std::max(0.0f, Size.x() - Total.x()), std::max(0.0f, Size.y() - Total.y())};
}

void validateNonNegative(float Value, char const* Name)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        throwInvalidArgument(std::string(Name) + " must be finite and nonnegative");
    }
}

bool isActivationKey(UIKeyEvent const& Event)
{
    return Event.Key == EKey::Space || Event.Key == EKey::Return;
}

} // namespace

Button::Button()
{
    setAcceptEvents(true);
    setFocusable(true);
}

Button::Button(std::unique_ptr<Widget> Content) : Button()
{
    setChild(std::move(Content));
    HasExplicitChild = true;
}

void Button::setText(std::string Value)
{
    if (Text == Value)
    {
        return;
    }
    Text = std::move(Value);
    rebuildContent();
}

void Button::setTextColor(Color Value)
{
    if (TextColor == Value)
    {
        return;
    }
    TextColor = Value;
    rebuildContent();
}

void Button::setFontSize(float Value)
{
    validateNonNegative(Value, "FontSize");
    if (FontSize == Value)
    {
        return;
    }
    FontSize = Value;
    rebuildContent();
}

void Button::setFontWeight(float Value)
{
    if (FontWeight == Value)
    {
        return;
    }
    FontWeight = Value;
    rebuildContent();
}

void Button::setIcon(std::string Name)
{
    if (IconName == Name)
    {
        return;
    }
    IconName = std::move(Name);
    rebuildContent();
}

void Button::setIconSize(float Value)
{
    validateNonNegative(Value, "IconSize");
    if (IconSize == Value)
    {
        return;
    }
    IconSize = Value;
    rebuildContent();
}

void Button::setIconPosition(EIconPosition Value)
{
    if (IconPosition == Value)
    {
        return;
    }
    IconPosition = Value;
    rebuildContent();
}

void Button::setIconTextSpacing(float Value)
{
    validateNonNegative(Value, "IconTextSpacing");
    if (ContentSpacing == Value)
    {
        return;
    }
    ContentSpacing = Value;
    rebuildContent();
}

void Button::setMinSize(Vec2f Value)
{
    if (MinSize == Value)
    {
        return;
    }
    MinSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void Button::setMinWidth(float Value)
{
    validateNonNegative(Value, "MinWidth");
    if (MinSize.x() == Value)
    {
        return;
    }
    MinSize = {Value, MinSize.y()};
    invalidate(EInvalidationReason::IVisual);
}

void Button::setMinHeight(float Value)
{
    validateNonNegative(Value, "MinHeight");
    if (MinSize.y() == Value)
    {
        return;
    }
    MinSize = {MinSize.x(), Value};
    invalidate(EInvalidationReason::IVisual);
}

void Button::setButtonType(EButtonType Value)
{
    if (ButtonType == Value)
    {
        return;
    }
    ButtonType = Value;
    invalidateVisual();
}

// 图标 + 文字 → 内部容器(未显式挂接子控件时); 内容字段变化即重建(冷路径).
void Button::rebuildContent()
{
    if (HasExplicitChild)
    {
        invalidateVisual();
        return;
    }
    bool const HasIcon = !IconName.empty();
    if (Text.empty() && !HasIcon)
    {
        return;   // 内容为空: 保持无子控件(纯色块按钮)
    }
    // 排布容器: 横向/纵向按 IconPosition; 垂直模式图标在上(文字在下), Top 与 Bottom 语义由顺序决定.
    auto MakeImage = [&]() -> std::unique_ptr<Widget> {
        auto ImageWidgetPtr = std::make_unique<ImageWidget>();
        ImageWidgetPtr->setSource(IconName);
        ImageWidgetPtr->setSize({IconSize, IconSize});
        return ImageWidgetPtr;
    };
    auto MakeText = [&]() -> std::unique_ptr<Widget> {
        auto TextWidgetPtr = std::make_unique<TextWidget>(Text);
        TextWidgetPtr->setColor(TextColor);
        TextWidgetPtr->setFontSize(FontSize);
        return TextWidgetPtr;
    };
    std::unique_ptr<Widget> Content;
    if (HasIcon && !Text.empty())
    {
        bool const Horizontal = IconPosition == EIconPosition::Left || IconPosition == EIconPosition::Right;
        std::unique_ptr<FlexibleBox> Box;
        if (Horizontal)
        {
            Box = std::make_unique<HorizontalBox>();
        }
        else
        {
            Box = std::make_unique<VerticalBox>();
        }
        Box->setSpacing(ContentSpacing);
        Box->setCrossAxisAlignment(ECrossAxisAlignment::Center);
        Box->setMainAxisAlignment(EMainAxisAlignment::Center);
        std::unique_ptr<Widget> First;
        std::unique_ptr<Widget> Second;
        if (IconPosition == EIconPosition::Left || IconPosition == EIconPosition::Top)
        {
            First = MakeImage();
            Second = MakeText();
        }
        else
        {
            First = MakeText();
            Second = MakeImage();
        }
        Box->addChild(std::move(First));
        Box->addChild(std::move(Second));
        Content = std::move(Box);
    }
    else if (HasIcon)
    {
        Content = MakeImage();
    }
    else
    {
        Content = MakeText();
    }
    setChild(std::move(Content));
    if (auto* Slot = childSlot())
    {
        Slot->setPadding(PaddingValue);
        Slot->setLayoutEnabled(true);
    }
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

bool Button::attachChild(std::unique_ptr<Widget> Child)
{
    HasExplicitChild = true;
    return ContentWidget::attachChild(std::move(Child));
}

void Button::setBackgroundColor(Color Value)
{
    BackgroundColor = Value;
    invalidateVisual();
}

void Button::setHoverColor(Color Value)
{
    HoverColor = Value;
    invalidateVisual();
}

void Button::setPressedColor(Color Value)
{
    PressedColor = Value;
    invalidateVisual();
}

void Button::setDisabledColor(Color Value)
{
    DisabledColor = Value;
    invalidateVisual();
}

void Button::setBorderThickness(float Value)
{
    validateNonNegative(Value, "BorderThickness");
    BorderThickness = Value;
    invalidateVisual();
}

void Button::setCornerRadius(float Value)
{
    validateNonNegative(Value, "CornerRadius");
    CornerRadius = Value;
    invalidateVisual();
}

void Button::setPadding(Padding Value)
{
    PaddingValue = Value;
    if (auto* Slot = childSlot())
    {
        Slot->setPadding(Value);
    }
}

void Button::setEnabled(bool Value)
{
    if (isEnabled() == Value)
    {
        return;
    }
    Widget::setEnabled(Value);
    if (!Value)
    {
        // 用状态位助手复位, 使 Hover/Pressed 变化回调保持同步.
        setPressed(false);
        KeyPressed = false;
    }
    invalidateVisual();
}

Vec2f Button::onMeasure(MeasureConstraints Constraints) const
{
    const Vec2f Inner = subtractPadding({Constraints.MaxW, Constraints.MaxH}, PaddingValue);
    Vec2f Desired{};
    if (Widget const* Child = child())
    {
        Desired = Child->measure({0, Inner.x(), 0, Inner.y()});
    }
    Desired = Desired + paddingSize(PaddingValue);
    // 最小尺寸钳制(json "min-size" / "min-width" / "min-height").
    Desired = {std::max(Desired.x(), MinSize.x()), std::max(Desired.y(), MinSize.y())};
    return Desired;
}

void Button::onArrange(Rect)
{
    syncChildSlot();
}

void Button::onPaint(PaintContext& Context) const
{
    const Rect R{0, 0, bounds().W, bounds().H};
    Context.fillRoundedRect(R, CornerRadius, effectiveFillColor());
    if (BorderThickness > 0)
    {
        Context.strokeRoundedRect(R, CornerRadius, BorderColor, BorderThickness);
    }
}

void Button::onStateChanged(EWidgetState OldState, EWidgetState NewState)
{
    Widget::onStateChanged(OldState, NewState);
    const bool Hovered = hasState(NewState, EWidgetState::Hovered);
    const bool Pressed = hasState(NewState, EWidgetState::Pressed);
    const bool OldHovered = hasState(OldState, EWidgetState::Hovered);
    const bool OldPressed = hasState(OldState, EWidgetState::Pressed);
    if (Hovered != OldHovered && !HoverChanged.isEmpty())
    {
        HoverChanged(Hovered);
    }
    if (Pressed != OldPressed && !PressedChanged.isEmpty())
    {
        PressedChanged(Pressed);
    }
}

EventReply Button::onPointerDown(UIPointerEvent const& Event, Point)
{
    if (!isEffectivelyEnabled() || Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    setPressed(true);
    RepeatElapsed = 0.0f;   // 连发计时从按下起算
    if (!Down.isEmpty())
    {
        Down();
    }
    return EventReplyHandled;
}

EventReply Button::onPointerUp(UIPointerEvent const& Event, Point)
{
    if (Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    setPressed(false);
    if (!isEffectivelyEnabled())
    {
        return EventReplyUnhandled;
    }
    if (!Up.isEmpty())
    {
        Up();
    }
    return EventReplyHandled;
}

EventReply Button::onPointerClicked(UIPointerEvent const& Event, Point)
{
    if (!isEffectivelyEnabled() || Event.Button != 0)
    {
        return EventReplyUnhandled;
    }
    fireClick();
    return EventReplyHandled;
}

EventReply Button::onPointerEnter(UIPointerEvent const&, Point)
{
    // 悬停状态位由路由层维护(§2.1); 此处仅处理视觉与回调经 onStateChanged 触发.
    return isEffectivelyEnabled() ? EventReplyHandled : EventReplyUnhandled;
}

EventReply Button::onPointerLeave(UIPointerEvent const&, Point)
{
    // 指针移出时取消按下视觉, 避免拖出后释放导致状态滞留(参考语义).
    setPressed(false);
    return isEffectivelyEnabled() ? EventReplyHandled : EventReplyUnhandled;
}

EventReply Button::onkeydown(UIKeyEvent const& Event)
{
    if (!isEffectivelyEnabled() || !isActivationKey(Event))
    {
        return EventReplyUnhandled;
    }
    if (Event.Repeat)
    {
        return EventReplyHandled;
    }
    KeyPressed = true;
    setPressed(true);
    return EventReplyHandled;
}

EventReply Button::onkeyup(UIKeyEvent const& Event)
{
    if (!isActivationKey(Event))
    {
        return EventReplyUnhandled;
    }
    const bool WasPressed = KeyPressed;
    KeyPressed = false;
    setPressed(false);
    if (isEffectivelyEnabled() && WasPressed)
    {
        fireClick();
        return EventReplyHandled;
    }
    return EventReplyUnhandled;
}

void Button::onFocusLost()
{
    setPressed(false);   // §5.4 兼容: 失焦复位按压态
}

Color Button::effectiveFillColor() const noexcept
{
    if (!isEffectivelyEnabled())
    {
        return DisabledColor;
    }
    if (isPressed())
    {
        return PressedColor;
    }
    if (isHovered())
    {
        return HoverColor;
    }
    return BackgroundColor;
}

void Button::setPressed(bool Value)
{
    setStateBits(EWidgetState::Pressed, Value);
}

void Button::fireClick()
{
    if (!Click.isEmpty())
    {
        Click();
    }
}

void Button::onTick(float DeltaSeconds)
{
    // 按住连发(repeat): 间隔累计, 到点触发 Click 一次.
    RepeatElapsed += DeltaSeconds;
    float const Interval = std::max(0.03f, RepeatInterval);
    while (RepeatElapsed >= Interval)
    {
        RepeatElapsed -= Interval;
        fireClick();
        invokeWidgetHandler(*this, EWidgetEvent::Click, Point{});
    }
}

void Button::syncChildSlot()
{
    if (auto* Slot = childSlot())
    {
        if (!Slot->isLayoutEnabled())
        {
            Slot->setLayoutEnabled(true);
        }
        const Padding Current = Slot->padding();
        if (Current.L != PaddingValue.L || Current.T != PaddingValue.T ||
            Current.R != PaddingValue.R || Current.B != PaddingValue.B)
        {
            Slot->setPadding(PaddingValue);
        }
    }
}

} // namespace caelum::ui
