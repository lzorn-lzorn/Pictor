#include <caelum/widgets/Panel.hpp>

#include <caelum/Error.hpp>
#include <caelum/PaintContext.hpp>

#include <cmath>

namespace caelum::ui {

void Panel::setBackgroundColor(Color Value) {
    if (BackgroundColor == Value) {
        return;
    }
    BackgroundColor = Value;
    invalidate(EInvalidationReason::Paint);
}

void Panel::setCornerRadius(float Value) {
    if (!std::isfinite(Value) || Value < 0) {
        throwInvalidArgument("CornerRadius must be finite and nonnegative");
    }
    if (CornerRadius == Value) {
        return;
    }
    CornerRadius = Value;
    invalidate(EInvalidationReason::Paint);
}

void Panel::onPaint(PaintContext& Context) const {
    const Rect R{0, 0, bounds().W, bounds().H};
    if (R.W <= 0 || R.H <= 0) {
        return;
    }
    Context.fillRoundedRect(R, CornerRadius, BackgroundColor);
}

} // namespace caelum::ui
