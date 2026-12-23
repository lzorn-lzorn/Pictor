// RingLoader.cpp — 环形加载器实现(开口圆弧 + 旋转相位).

#include <caelum/widgets/RingLoader.hpp>

#include <caelum/PaintContext.hpp>

#include <caelum/Error.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {
constexpr float Pi = 3.14159265358979323846f;
// 开口角度(弧缺角, 弧度).
constexpr float GapAngle = Pi * 0.5f;
} // namespace

void RingLoader::setSpinning(bool Value) noexcept
{
    if (Spinning == Value)
    {
        return;
    }
    Spinning = Value;
    invalidate(EInvalidationReason::Paint);
}

void RingLoader::setColor(Color Value)
{
    if (RingColor == Value)
    {
        return;
    }
    RingColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void RingLoader::setThickness(float Value)
{
    if (!std::isfinite(Value) || Value <= 0)
    {
        throwInvalidArgument("RingLoader thickness must be finite and positive");
    }
    if (Thickness == Value)
    {
        return;
    }
    Thickness = Value;
    invalidate(EInvalidationReason::Paint);
}

void RingLoader::setSpeed(float Value)
{
    if (!std::isfinite(Value) || Value < 0)
    {
        throwInvalidArgument("RingLoader speed must be finite and nonnegative");
    }
    Speed = Value;
}

void RingLoader::setPreferredSize(Vec2f Value)
{
    if (PreferredSize == Value)
    {
        return;
    }
    PreferredSize = Value;
    invalidate(EInvalidationReason::IVisual);
}

void RingLoader::advance(float DeltaSeconds)
{
    if (!Spinning || DeltaSeconds <= 0)
    {
        return;
    }
    setPhase(Phase + DeltaSeconds * Speed * 2.0f * Pi);
}

void RingLoader::setPhase(float Value) noexcept
{
    Phase = std::fmod(Value, 2.0f * Pi);
    if (Phase < 0)
    {
        Phase += 2.0f * Pi;
    }
    invalidate(EInvalidationReason::Paint);
}

Vec2f RingLoader::onMeasure(MeasureConstraints) const
{
    return PreferredSize;
}

void RingLoader::onPaint(PaintContext& Context) const
{
    Rect const Bounds = bounds();
    float const Radius = std::max(0.0f, std::min(Bounds.W, Bounds.H) * 0.5f - Thickness * 0.5f);
    if (Radius <= 0)
    {
        return;
    }
    // 开口弧: 从 Phase 起扫 (2π - 缺口); 缺口固定在下侧旋转方向.
    float const Sweep = 2.0f * Pi - GapAngle;
    Context.drawArc({Bounds.W * 0.5f, Bounds.H * 0.5f}, Radius, Phase, Sweep,
                    RingColor, Thickness);
}

} // namespace caelum::ui
