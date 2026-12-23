// ProgressBar.cpp — 进度条实现.

#include <caelum/widgets/ProgressBar.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

void ProgressBar::setRange(float MinValue, float MaxValue)
{
    if (!std::isfinite(MinValue) || !std::isfinite(MaxValue) || MinValue >= MaxValue)
    {
        return;   // 非法范围拒绝(规格: 校验要求 min < max)
    }
    Min = MinValue;
    Max = MaxValue;
    Value = std::clamp(Value, Min, Max);
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setValue(float NewValue)
{
    NewValue = std::clamp(NewValue, Min, Max);
    if (Value == NewValue)
    {
        return;
    }
    Value = NewValue;
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setIndeterminate(bool ValueFlag)
{
    if (Indeterminate == ValueFlag)
    {
        return;
    }
    Indeterminate = ValueFlag;
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setVertical(bool ValueFlag)
{
    if (Vertical == ValueFlag)
    {
        return;
    }
    Vertical = ValueFlag;
    invalidate(EInvalidationReason::IVisual);
}

void ProgressBar::setShowText(bool ValueFlag)
{
    if (ShowText == ValueFlag)
    {
        return;
    }
    ShowText = ValueFlag;
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setBarColor(Color ValueFlag)
{
    if (BarColor == ValueFlag)
    {
        return;
    }
    BarColor = ValueFlag;
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setBackgroundColor(Color ValueFlag)
{
    if (TrackColor == ValueFlag)
    {
        return;
    }
    TrackColor = ValueFlag;
    invalidate(EInvalidationReason::Paint);
}

void ProgressBar::setPreferredSize(Vec2f ValueFlag)
{
    if (PreferredSize == ValueFlag)
    {
        return;
    }
    PreferredSize = ValueFlag;
    invalidate(EInvalidationReason::IVisual);
}

Vec2f ProgressBar::onMeasure(MeasureConstraints) const
{
    return Vertical ? Vec2f{PreferredSize.y(), PreferredSize.x()} : PreferredSize;
}

void ProgressBar::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    Context.fillRoundedRect({0, 0, B.W, B.H}, std::min(B.W, B.H) * 0.5f, TrackColor);
    float const Fraction = Indeterminate ? 0.33f
        : (Max > Min ? std::clamp((Value - Min) / (Max - Min), 0.0f, 1.0f) : 0.0f);
    Rect Fill{0, 0, B.W * (Vertical ? 1.0f : Fraction), B.H * (Vertical ? Fraction : 1.0f)};
    if (Vertical)
    {
        // 垂直: 底部向上填充.
        Fill = {0, B.H * (1.0f - Fraction), B.W, B.H * Fraction};
    }
    Context.fillRoundedRect(Fill, std::min(Fill.W, Fill.H) * 0.5f, BarColor);
    // 百分比文本(show-text; 不确定态显示无文本).
    if (ShowText && !Indeterminate)
    {
        float const Percent = (Max > Min) ? (Value - Min) / (Max - Min) * 100.0f : 0.0f;
        auto Engine = FontService::self().createTextLayoutEngine();
        Engine->setFontSize(std::max(8.0f, std::min(B.H, B.W) * 0.5f));
        Engine->setText("{:.0f}%", Percent);
        Engine->setColor({1, 1, 1, 1});
        Vec2f const TextSize = Engine->measure();
        Context.pushTransform(Transform{1, 0, 0, 1,
                                        (B.W - TextSize.x()) * 0.5f,
                                        (B.H - TextSize.y()) * 0.5f});
        Engine->paint(Context);
        Context.popTransform();
    }
}

void ProgressBar::describe(AccessibilityNode& Node) const
{
    Node.Role = EAccessibilityRole::ProgressBar;
    float const Percent = Indeterminate ? -1.0f
        : (Max > Min ? (Value - Min) / (Max - Min) * 100.0f : 0.0f);
    Node.Value = std::to_string(static_cast<int>(std::lround(Percent)));
}

} // namespace caelum::ui
