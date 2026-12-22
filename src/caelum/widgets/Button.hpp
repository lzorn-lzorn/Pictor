// Button.hpp — 按钮控件(参考实现 ButtonWidget 的收编 + 状态位升级).
//
// 状态机(与参考一致, §16): Down 按压 / Up 复位 / 按下释放同目标 Clicked /
// Enter-Hover / Leave 复位按压 / Space-Enter 键盘触发(KeyDown 非 Repeat 按压,
// KeyUp 触发 Click) / 失焦复位按压(§5.4 兼容)。
// 升级: Hovered/Pressed 由路由层状态位驱动(§2.1), hoverChanged/
// pressedChanged 回调经 onStateChanged 钩子触发, 对外 API 不变。

#pragma once

#include <caelum/widgets/Widget.hpp>

#include <caelum/Delegate.hpp>

#include <memory>

namespace caelum::ui {

class Button : public ContentWidget
{
public:
    using ClickCallback = Delegate<void()>;
    using BoolCallback = Delegate<void(bool)>;   // 参数 = 是否悬停/按下

    Button();
    explicit Button(std::unique_ptr<Widget> Content);

    // ---- 事件回调 ----
    ClickCallback& click() noexcept { return Click; }
    ClickCallback& down() noexcept { return Down; }
    ClickCallback& up() noexcept { return Up; }
    BoolCallback& hoverChanged() noexcept { return HoverChanged; }
    BoolCallback& pressedChanged() noexcept { return PressedChanged; }

    // ---- 视觉样式 ----
    void setBackgroundColor(Color Value);
    Color backgroundColor() const noexcept { return BackgroundColor; }
    void setHoverColor(Color Value);
    Color hoverColor() const noexcept { return HoverColor; }
    void setPressedColor(Color Value);
    Color pressedColor() const noexcept { return PressedColor; }
    void setDisabledColor(Color Value);
    Color disabledColor() const noexcept { return DisabledColor; }
    void setBorderColor(Color Value) { BorderColor = Value; invalidate(EInvalidationReason::Paint); }
    Color borderColor() const noexcept { return BorderColor; }
    // 描边粗细(逻辑单位, 0 表示无描边).
    void setBorderThickness(float Value);
    float borderThickness() const noexcept { return BorderThickness; }
    // 圆角半径(逻辑单位, 0 表示直角).
    void setCornerRadius(float Value);
    float cornerRadius() const noexcept { return CornerRadius; }

    // 内容内边距: 立即应用到已有子插槽; 无子控件时暂存, 挂接后自动同步.
    void setPadding(Padding Value);
    Padding padding() const noexcept { return PaddingValue; }

    // ---- 交互状态 ----
    void setEnabled(bool Value);   // 覆盖基类: 禁用时复位悬停/按压
    bool isPressed() const noexcept { return Widget::isPressed(); }
    bool isHovered() const noexcept { return Widget::isHovered(); }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    void onStateChanged(EWidgetState OldState, EWidgetState NewState) override;

    EventReply onPointerDown(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerUp(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerEnter(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerLeave(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onkeydown(UIKeyEvent const& Event) override;
    EventReply onkeyup(UIKeyEvent const& Event) override;
    void onFocusLost() override;
    [[nodiscard]] ECursorShape cursorShape() const noexcept override { return ECursorShape::Hand; }

private:
    Color effectiveFillColor() const noexcept;
    void setPressed(bool Value);
    void fireClick();
    // 使子插槽布局与内边距与本地存储一致(供 onArrange 在排列前同步, 参考语义).
    void syncChildSlot();
    void invalidateVisual() { invalidate(EInvalidationReason::Paint); }

    ClickCallback Click;
    ClickCallback Down;
    ClickCallback Up;
    BoolCallback HoverChanged;
    BoolCallback PressedChanged;

    Color BackgroundColor{0.20f, 0.45f, 0.90f, 1.0f};
    Color HoverColor{0.30f, 0.60f, 1.00f, 1.0f};
    Color PressedColor{0.12f, 0.30f, 0.65f, 1.0f};
    Color DisabledColor{0.50f, 0.50f, 0.50f, 0.50f};
    Color BorderColor{0.00f, 0.00f, 0.00f, 1.0f};
    float BorderThickness{0.0f};
    float CornerRadius{4.0f};
    Padding PaddingValue{};
    bool KeyPressed{false};
};

} // namespace caelum::ui
