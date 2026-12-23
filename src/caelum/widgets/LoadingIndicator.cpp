// LoadingIndicator.cpp — 遮罩式加载指示器实现.

#include <caelum/widgets/LoadingIndicator.hpp>

#include <caelum/PaintContext.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {
constexpr float Pi = 3.14159265358979323846f;
constexpr float GapAngle = Pi * 0.5f;
} // namespace

LoadingIndicator::LoadingIndicator()
{
    setVisibility(EVisibility::Hidden);   // 默认不显示(loading=false)
}

void LoadingIndicator::setLoading(bool Value)
{
    if (Loading == Value)
    {
        return;
    }
    Loading = Value;
    setVisibility(Value ? EVisibility::Visible : EVisibility::Hidden);
    // 命中拦截: 加载中且挡输入 → 自身成为命中目标(吞掉下层输入).
    setAcceptEvents(Value && BlockInput);
    invalidate(EInvalidationReason::Paint | EInvalidationReason::hitTest);
}

void LoadingIndicator::setProgress(float Value)
{
    Value = std::clamp(Value, 0.0f, 1.0f);
    if (Progress == Value)
    {
        return;
    }
    Progress = Value;
    invalidate(EInvalidationReason::Paint);
}

void LoadingIndicator::setIndeterminate(bool Value)
{
    if (Indeterminate == Value)
    {
        return;
    }
    Indeterminate = Value;
    invalidate(EInvalidationReason::Paint);
}

void LoadingIndicator::setText(std::string Value)
{
    if (Text == Value)
    {
        return;
    }
    Text = std::move(Value);
    invalidate(EInvalidationReason::Paint);
}

void LoadingIndicator::setBlockInput(bool Value)
{
    if (BlockInput == Value)
    {
        return;
    }
    BlockInput = Value;
    setAcceptEvents(Loading && BlockInput);
    invalidate(EInvalidationReason::hitTest);
}

void LoadingIndicator::setOverlayColor(Color Value)
{
    if (OverlayColor == Value)
    {
        return;
    }
    OverlayColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void LoadingIndicator::setSpinnerSize(Vec2f Value)
{
    if (SpinnerSize == Value)
    {
        return;
    }
    SpinnerSize = Value;
    invalidate(EInvalidationReason::Paint);
}

Vec2f LoadingIndicator::onMeasure(MeasureConstraints) const
{
    return {0, 0};   // 遮罩类: 尺寸由 slot 决定
}

EventReply LoadingIndicator::onPointerDown(UIPointerEvent const&, Point)
{
    return (Loading && BlockInput) ? EventReplyHandled : EventReplyUnhandled;
}

EventReply LoadingIndicator::onPointerClicked(UIPointerEvent const&, Point)
{
    return (Loading && BlockInput) ? EventReplyHandled : EventReplyUnhandled;
}

EventReply LoadingIndicator::onPointerMoved(UIPointerEvent const&, Point)
{
    return (Loading && BlockInput) ? EventReplyHandled : EventReplyUnhandled;
}

EventReply LoadingIndicator::onPointerWheel(UIPointerEvent const&, Point)
{
    return (Loading && BlockInput) ? EventReplyHandled : EventReplyUnhandled;
}

void LoadingIndicator::onPaint(PaintContext& Context) const
{
    if (!Loading)
    {
        return;
    }
    Rect const B = bounds();
    // 遮罩.
    if (OverlayColor.a() > 0)
    {
        Context.fillRect({0, 0, B.W, B.H}, OverlayColor);
    }
    // 指示器(确定: 进度弧; 不确定: 旋转环占位 —— 相位由宿主驱动时重绘).
    Point const Center{B.W * 0.5f, B.H * 0.5f};
    float const Radius = std::max(0.0f, std::min(SpinnerSize.x(), SpinnerSize.y()) * 0.5f);
    if (Radius <= 0)
    {
        return;
    }
    if (Indeterminate)
    {
        // 旋转环: 相位由 UIRoot::tick 驱动(onTick), 每帧重绘.
        Context.drawArc(Center, Radius, Phase, 2.0f * Pi - GapAngle, Color{1, 1, 1, 1}, 4.0f);
    }
    else
    {
        Context.drawArc(Center, Radius, -Pi * 0.5f, Progress * 2.0f * Pi,
                        Color{1, 1, 1, 1}, 4.0f);
    }
}

} // namespace caelum::ui
