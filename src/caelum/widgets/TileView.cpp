// TileView.cpp — 瓦片网格实现.

#include <caelum/widgets/TileView.hpp>

#include <caelum/UITemplateEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

TileView::TileView()
{
    setAcceptEvents(true);
}

void TileView::setItems(std::vector<infra::SerdeADT> Items)
{
    this->Items = std::move(Items);
    ScrollOffset = 0;
    FirstVisible = 0;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void TileView::setItemTemplate(std::string Id)
{
    TemplateId = std::move(Id);
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void TileView::setTileSize(Vec2f Value)
{
    TileSize = {std::max(8.0f, Value.x()), std::max(8.0f, Value.y())};
    invalidate(EInvalidationReason::IVisual);
}

void TileView::setSpacing(float Value)
{
    Spacing = std::max(0.0f, Value);
    invalidate(EInvalidationReason::IVisual);
}

void TileView::setSelectionMode(ESelectionMode Value)
{
    SelectionMode = Value;
    invalidate(EInvalidationReason::Paint);
}

void TileView::setScrollOffset(float Value)
{
    Value = std::max(0.0f, Value);
    if (ScrollOffset == Value)
    {
        return;
    }
    ScrollOffset = Value;
    invalidate(EInvalidationReason::IVisual);
}

int32_t TileView::effectiveColumns() const
{
    if (Columns > 0)
    {
        return Columns;
    }
    Rect const B = bounds();
    int32_t const Fits = static_cast<int32_t>((B.W + Spacing) / (TileSize.x() + Spacing));
    return std::max(1, Fits);
}

void TileView::rebuildVisible()
{
    Rect const B = bounds();
    VisibleCols = effectiveColumns();
    int32_t const RowSpan = static_cast<int32_t>(TileSize.y() + Spacing);
    int32_t const FirstRow = RowSpan > 0 ? static_cast<int32_t>(ScrollOffset / RowSpan) : 0;
    int32_t const Rows = RowSpan > 0 ? static_cast<int32_t>(std::ceil(B.H / RowSpan)) + 1 : 0;
    FirstVisible = static_cast<size_t>(std::max(0, FirstRow)) * static_cast<size_t>(VisibleCols);
    size_t const Count = std::min(Items.size() - FirstVisible,
                                  static_cast<size_t>(Rows) * static_cast<size_t>(VisibleCols));
    // 回收池(rebind 复用; 滚动稳态零实例化).
    for (auto& Item : VisibleItems)
    {
        if (Item && Pool.size() < MaxPoolSize)
        {
            Pool.push_back(std::move(Item));
        }
    }
    VisibleItems.clear();
    VisibleItems.reserve(Count);
    for (size_t I = 0; I < Count; ++I)
    {
        std::unique_ptr<Widget> Item;
        if (!Pool.empty())
        {
            Item = std::move(Pool.back());
            Pool.pop_back();
            UIItemTemplateRegistry::instance().rebind(TemplateId, *Item, Items[FirstVisible + I]);
        }
        else
        {
            Item = instantiateItemTemplate(TemplateId, Items[FirstVisible + I]);
        }
        VisibleItems.push_back(std::move(Item));
    }
}

Vec2f TileView::onMeasure(MeasureConstraints Constraints) const
{
    int32_t const Cols = Columns > 0 ? Columns : std::max(1, static_cast<int32_t>(Constraints.MaxW / (TileSize.x() + Spacing)));
    float const W = Cols * TileSize.x() + (Cols - 1) * Spacing;
    return {W, 240.0f};
}

void TileView::arrangeChildren(Rect)
{
    rebuildVisible();
    Rect const B = bounds();
    for (size_t I = 0; I < VisibleItems.size(); ++I)
    {
        if (!VisibleItems[I])
        {
            continue;
        }
        size_t const GlobalIndex = FirstVisible + I;
        int32_t const Row = static_cast<int32_t>(GlobalIndex / static_cast<size_t>(VisibleCols));
        int32_t const Col = static_cast<int32_t>(GlobalIndex % static_cast<size_t>(VisibleCols));
        float const X = Col * (TileSize.x() + Spacing);
        float const Y = Row * (TileSize.y() + Spacing) - ScrollOffset;
        VisibleItems[I]->arrange({X, Y, TileSize.x(), TileSize.y()});
    }
}

void TileView::paintChildren(PaintContext& Context) const
{
    Rect const B = bounds();
    Context.pushClip({0, 0, B.W, B.H});
    for (auto const& Item : VisibleItems)
    {
        if (Item)
        {
            Item->paint(Context);
        }
    }
    Context.popClip();
}

Widget const* TileView::hitTestChildren(Point Position) const
{
    for (auto const& Item : VisibleItems)
    {
        if (!Item)
        {
            continue;
        }
        Point const Local{Position.x() - Item->bounds().X, Position.y() - Item->bounds().Y};
        if (Widget const* Hit = Item->hitTest(Local))
        {
            return Hit;
        }
    }
    return nullptr;
}

EventReply TileView::onPointerWheel(UIPointerEvent const& Event, Point)
{
    if (Event.ScrollY == 0)
    {
        return EventReplyUnhandled;
    }
    float const Before = ScrollOffset;
    setScrollOffset(ScrollOffset - Event.ScrollY * 48.0f);
    return ScrollOffset != Before ? EventReplyHandled : EventReplyUnhandled;
}

EventReply TileView::onPointerClicked(UIPointerEvent const&, Point LocalPoint)
{
    if (SelectionMode == ESelectionMode::None)
    {
        return EventReplyUnhandled;
    }
    int32_t const Row = static_cast<int32_t>((LocalPoint.y() + ScrollOffset) / (TileSize.y() + Spacing));
    int32_t const Col = static_cast<int32_t>(LocalPoint.x() / (TileSize.x() + Spacing));
    size_t const Index = static_cast<size_t>(std::max(0, Row)) * static_cast<size_t>(VisibleCols) +
                         static_cast<size_t>(std::max(0, Col));
    if (Index >= Items.size())
    {
        return EventReplyUnhandled;
    }
    invokeWidgetHandler(*this, EWidgetEvent::ItemClick, LocalPoint);
    invalidate(EInvalidationReason::Paint);
    return EventReplyHandled;
}

} // namespace caelum::ui
