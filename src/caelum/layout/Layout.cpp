#include <caelum/layout/Layout.hpp>

#include <caelum/layout/WidgetGeometry.hpp>

#include <caelum/Error.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace caelum::ui {

namespace {

bool isFiniteValue(Vec2f Value)
{
    return std::isfinite(Value.x()) && std::isfinite(Value.y());
}

bool isNormalized(Vec2f Value)
{
    return isFiniteValue(Value) && Value.x() >= 0 && Value.x() <= 1 && Value.y() >= 0 && Value.y() <= 1;
}

} // namespace

void validateLayoutsize(Vec2f Size)
{
    if (!isFiniteValue(Size) || Size.x() < 0 || Size.y() < 0)
    {
        throwInvalidArgument("Layout Size must be finite and nonnegative");
    }
}

void validateLayoutBounds(Rect Bounds)
{
    validateLayoutsize(Bounds.sizeOf());
    if (!isFiniteValue(Bounds.position()))
    {
        throwInvalidArgument("Layout position must be finite");
    }
}

void validateConstraints(MeasureConstraints C)
{
    // NaN 比较为 false → 进入抛出分支; 上界允许 +inf(自然尺寸测量).
    if (!(C.MinW >= 0) || !(C.MinH >= 0) || !(C.MaxW >= C.MinW) || !(C.MaxH >= C.MinH))
    {
        throwInvalidArgument("Invalid measure constraints");
    }
}

void Layout::setPreset(LayoutPreset Preset)
{
    constexpr std::array<Anchors, 16> Values{{
        {{0, 0}, {0, 0}}, {{0.5f, 0}, {0.5f, 0}}, {{1, 0}, {1, 0}},
        {{0, 0.5f}, {0, 0.5f}}, {{0.5f, 0.5f}, {0.5f, 0.5f}}, {{1, 0.5f}, {1, 0.5f}},
        {{0, 1}, {0, 1}}, {{0.5f, 1}, {0.5f, 1}}, {{1, 1}, {1, 1}},
        {{0, 0}, {1, 0}}, {{0, 0.5f}, {1, 0.5f}}, {{0, 1}, {1, 1}},
        {{0, 0}, {0, 1}}, {{0.5f, 0}, {0.5f, 1}}, {{1, 0}, {1, 1}},
        {{0, 0}, {1, 1}},
    }};
    const auto Index = static_cast<size_t>(Preset);
    if (Index >= Values.size())
    {
        throwInvalidArgument("Unknown anchor preset");
    }
    Anchor = Values[Index];
    Pivot = (Anchor.Min + Anchor.Max) * 0.5f;
}

void Layout::validate() const
{
    if (!isNormalized(Anchor.Min) || !isNormalized(Anchor.Max) ||
        Anchor.Min.x() > Anchor.Max.x() || Anchor.Min.y() > Anchor.Max.y() ||
        !isNormalized(Pivot) || !isFiniteValue(Position) || !isFiniteValue(Size) ||
        Size.x() < 0 || Size.y() < 0 || !isFiniteValue(StartMargin) || !isFiniteValue(EndMargin) ||
        !std::isfinite(Rotation))
    {
        throwInvalidArgument("Invalid anchor layout");
    }
}

Rect Layout::calculateBounds(Rect ParentContent) const
{
    validate();
    validateLayoutBounds(ParentContent);
    const Vec2f ParentPosition = ParentContent.position();
    const Vec2f Parentsize = ParentContent.sizeOf();
    const Vec2f Start = ParentPosition + Anchor.Min * Parentsize;
    const Vec2f End = ParentPosition + Anchor.Max * Parentsize;
    // 固定轴: 原点 = 轴心(锚点+偏移) - pivot*Size.
    Vec2f ResultPosition = WidgetGeometry::originFromPivot(
        WidgetGeometry::anchorPoint(ParentPosition, Parentsize, Anchor.Min, Position), Pivot, Size);
    Vec2f Resultsize = Size;
    if (Anchor.Min.x() != Anchor.Max.x())
    {
        ResultPosition.x() = Start.x() + StartMargin.x();
        Resultsize.x() = std::max(0.0f, End.x() - Start.x() - StartMargin.x() - EndMargin.x());
    }
    if (Anchor.Min.y() != Anchor.Max.y())
    {
        ResultPosition.y() = Start.y() + StartMargin.y();
        Resultsize.y() = std::max(0.0f, End.y() - Start.y() - StartMargin.y() - EndMargin.y());
    }
    if (!isFiniteValue(ResultPosition) || !isFiniteValue(Resultsize))
    {
        throwInvalidArgument("Anchor layout overflow");
    }
    return {ResultPosition.x(), ResultPosition.y(), Resultsize.x(), Resultsize.y()};
}

} // namespace caelum::ui
