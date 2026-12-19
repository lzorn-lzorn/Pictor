#include <caelum/ui/Layout.hpp>

#include <caelum/ui/WidgetGeometry.hpp>

#include <caelum/Core/Error.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace caelum::ui {

namespace {

bool IsFinite(Vec2f Value)
{
    return std::isfinite(Value.X) && std::isfinite(Value.Y);
}

bool IsNormalized(Vec2f Value)
{
    return IsFinite(Value) && Value.X >= 0 && Value.X <= 1 && Value.Y >= 0 && Value.Y <= 1;
}

} // namespace

void ValidateLayoutSize(Vec2f Size)
{
    if (!IsFinite(Size) || Size.X < 0 || Size.Y < 0)
    {
        ThrowInvalidArgument("Layout size must be finite and nonnegative");
    }
}

void ValidateLayoutBounds(Rect Bounds)
{
    ValidateLayoutSize(Bounds.SizeOf());
    if (!IsFinite(Bounds.Position()))
    {
        ThrowInvalidArgument("Layout position must be finite");
    }
}

void ValidateConstraints(MeasureConstraints C)
{
    // NaN 比较为 false → 进入抛出分支; 上界允许 +inf(自然尺寸测量).
    if (!(C.MinW >= 0) || !(C.MinH >= 0) || !(C.MaxW >= C.MinW) || !(C.MaxH >= C.MinH))
    {
        ThrowInvalidArgument("Invalid measure constraints");
    }
}

void Layout::SetPreset(LayoutPreset Preset)
{
    constexpr std::array<Anchors, 16> Values{{
        {{0, 0}, {0, 0}}, {{0.5f, 0}, {0.5f, 0}}, {{1, 0}, {1, 0}},
        {{0, 0.5f}, {0, 0.5f}}, {{0.5f, 0.5f}, {0.5f, 0.5f}}, {{1, 0.5f}, {1, 0.5f}},
        {{0, 1}, {0, 1}}, {{0.5f, 1}, {0.5f, 1}}, {{1, 1}, {1, 1}},
        {{0, 0}, {1, 0}}, {{0, 0.5f}, {1, 0.5f}}, {{0, 1}, {1, 1}},
        {{0, 0}, {0, 1}}, {{0.5f, 0}, {0.5f, 1}}, {{1, 0}, {1, 1}},
        {{0, 0}, {1, 1}},
    }};
    const auto Index = static_cast<std::size_t>(Preset);
    if (Index >= Values.size())
    {
        ThrowInvalidArgument("Unknown anchor preset");
    }
    Anchor = Values[Index];
    Pivot = (Anchor.Min + Anchor.Max) * 0.5f;
}

void Layout::Validate() const
{
    if (!IsNormalized(Anchor.Min) || !IsNormalized(Anchor.Max) ||
        Anchor.Min.X > Anchor.Max.X || Anchor.Min.Y > Anchor.Max.Y ||
        !IsNormalized(Pivot) || !IsFinite(Position) || !IsFinite(Size) ||
        Size.X < 0 || Size.Y < 0 || !IsFinite(StartMargin) || !IsFinite(EndMargin) ||
        !std::isfinite(Rotation))
    {
        ThrowInvalidArgument("Invalid anchor layout");
    }
}

Rect Layout::CalculateBounds(Rect ParentContent) const
{
    Validate();
    ValidateLayoutBounds(ParentContent);
    const Vec2f ParentPosition = ParentContent.Position();
    const Vec2f ParentSize = ParentContent.SizeOf();
    const Vec2f Start = ParentPosition + Anchor.Min * ParentSize;
    const Vec2f End = ParentPosition + Anchor.Max * ParentSize;
    // 固定轴: 原点 = 轴心(锚点+偏移) - pivot*size.
    Vec2f ResultPosition = WidgetGeometry::OriginFromPivot(
        WidgetGeometry::AnchorPoint(ParentPosition, ParentSize, Anchor.Min, Position), Pivot, Size);
    Vec2f ResultSize = Size;
    if (Anchor.Min.X != Anchor.Max.X)
    {
        ResultPosition.X = Start.X + StartMargin.X;
        ResultSize.X = std::max(0.0f, End.X - Start.X - StartMargin.X - EndMargin.X);
    }
    if (Anchor.Min.Y != Anchor.Max.Y)
    {
        ResultPosition.Y = Start.Y + StartMargin.Y;
        ResultSize.Y = std::max(0.0f, End.Y - Start.Y - StartMargin.Y - EndMargin.Y);
    }
    if (!IsFinite(ResultPosition) || !IsFinite(ResultSize))
    {
        ThrowInvalidArgument("Anchor layout overflow");
    }
    return {ResultPosition.X, ResultPosition.Y, ResultSize.X, ResultSize.Y};
}

} // namespace caelum::ui
