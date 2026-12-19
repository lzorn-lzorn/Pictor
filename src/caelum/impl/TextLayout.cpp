// TextLayout.cpp — 文本排版结果的命中与光标吸附(参考实现原样).

#include <caelum/TextLayout.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace caelum::ui {

uint32_t TextLayout::hitTest(Point Position) const noexcept
{
    if (Carets.empty() || !std::isfinite(Position.x()) || !std::isfinite(Position.y()))
    {
        return 0;
    }
    TextCaret const* Best = &Carets.front();
    float BestVertical = std::numeric_limits<float>::infinity();
    float BestHorizontal = std::numeric_limits<float>::infinity();
    for (TextCaret const& Caret : Carets)
    {
        float const Center = Caret.Bounds.Y + Caret.Bounds.H * 0.5f;
        float const Vertical = std::abs(Position.y() - Center);
        float const Horizontal = std::abs(Position.x() - Caret.Bounds.X);
        if (Vertical < BestVertical || (Vertical == BestVertical && Horizontal < BestHorizontal))
        {
            Best = &Caret;
            BestVertical = Vertical;
            BestHorizontal = Horizontal;
        }
    }
    return Best->Offset;
}

Rect TextLayout::getCaretRect(uint32_t Offset) const noexcept
{
    TextCaret const* Best = nullptr;
    for (TextCaret const& Caret : Carets)
    {
        if (Caret.Offset <= Offset && (!Best || Caret.Offset >= Best->Offset))
        {
            Best = &Caret;
        }
    }
    return Best ? Best->Bounds : Rect{};
}

} // namespace caelum::ui
