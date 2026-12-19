// Button.hpp — 按钮控件(参考实现 ButtonWidget 的收编 + 状态位升级).
//
// 状态机(与参考一致, §16): Down 按压 / Up 复位 / 按下释放同目标 Clicked /
// Enter-Hover / Leave 复位按压 / Space-Enter 键盘触发(KeyDown 非 Repeat 按压,
// KeyUp 触发 Click) / 失焦复位按压(§5.4 兼容)。
// 升级: Hovered/Pressed 由路由层状态位驱动(§2.1), OnHoverChanged/
// OnPressedChanged 回调经 OnStateChanged 钩子触发, 对外 API 不变。

#pragma once

#include <caelum/ui/Widget.hpp>

#include <caelum/Core/Delegate.hpp>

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
    ClickCallback& OnClick() noexcept { return OnClick_; }
    ClickCallback& OnDown() noexcept { return OnDown_; }
    ClickCallback& OnUp() noexcept { return OnUp_; }
    BoolCallback& OnHoverChanged() noexcept { return OnHoverChanged_; }
    BoolCallback& OnPressedChanged() noexcept { return OnPressedChanged_; }

    // ---- 视觉样式 ----
    void SetBackgroundColor(Color Value);
    Color GetBackgroundColor() const noexcept { return BackgroundColor_; }
    void SetHoverColor(Color Value);
    Color GetHoverColor() const noexcept { return HoverColor_; }
    void SetPressedColor(Color Value);
    Color GetPressedColor() const noexcept { return PressedColor_; }
    void SetDisabledColor(Color Value);
    Color GetDisabledColor() const noexcept { return DisabledColor_; }
    void SetBorderColor(Color Value) { BorderColor_ = Value; Invalidate(EInvalidationReason::Paint); }
    Color GetBorderColor() const noexcept { return BorderColor_; }
    // 描边粗细(逻辑单位, 0 表示无描边).
    void SetBorderThickness(float Value);
    float GetBorderThickness() const noexcept { return BorderThickness_; }
    // 圆角半径(逻辑单位, 0 表示直角).
    void SetCornerRadius(float Value);
    float GetCornerRadius() const noexcept { return CornerRadius_; }

    // 内容内边距: 立即应用到已有子插槽; 无子控件时暂存, 挂接后自动同步.
    void SetPadding(Padding Value);
    Padding GetPadding() const noexcept { return PaddingValue_; }

    // ---- 交互状态 ----
    void SetEnabled(bool Value);   // 覆盖基类: 禁用时复位悬停/按压
    bool IsPressed() const noexcept { return Widget::IsPressed(); }
    bool IsHovered() const noexcept { return Widget::IsHovered(); }

protected:
    Vec2f OnMeasure(MeasureConstraints Constraints) const override;
    void OnArrange(Rect LocalContent) override;
    void OnPaint(PaintContext& Context) const override;
    void OnStateChanged(EWidgetState OldState, EWidgetState NewState) override;

    EventReply OnPointerDown(UiPointerEvent const& Event, Point LocalPoint) override;
    EventReply OnPointerUp(UiPointerEvent const& Event, Point LocalPoint) override;
    EventReply OnPointerClicked(UiPointerEvent const& Event, Point LocalPoint) override;
    EventReply OnPointerEnter(UiPointerEvent const& Event, Point LocalPoint) override;
    EventReply OnPointerLeave(UiPointerEvent const& Event, Point LocalPoint) override;
    EventReply OnKeyDown(UiKeyEvent const& Event) override;
    EventReply OnKeyUp(UiKeyEvent const& Event) override;
    void OnFocusLost() override;
    [[nodiscard]] ECursorShape GetCursorShape() const noexcept override { return ECursorShape::Hand; }

private:
    Color GetEffectiveFillColor() const noexcept;
    void SetPressed(bool Value);
    void FireClick();
    // 使子插槽布局与内边距与本地存储一致(供 OnArrange 在排列前同步, 参考语义).
    void SyncChildSlot();
    void InvalidateVisual() { Invalidate(EInvalidationReason::Paint); }

    ClickCallback OnClick_;
    ClickCallback OnDown_;
    ClickCallback OnUp_;
    BoolCallback OnHoverChanged_;
    BoolCallback OnPressedChanged_;

    Color BackgroundColor_{0.20f, 0.45f, 0.90f, 1.0f};
    Color HoverColor_{0.30f, 0.60f, 1.00f, 1.0f};
    Color PressedColor_{0.12f, 0.30f, 0.65f, 1.0f};
    Color DisabledColor_{0.50f, 0.50f, 0.50f, 0.50f};
    Color BorderColor_{0.00f, 0.00f, 0.00f, 1.0f};
    float BorderThickness_{0.0f};
    float CornerRadius_{4.0f};
    Padding PaddingValue_{};
    bool KeyPressed_{false};
};

} // namespace caelum::ui
