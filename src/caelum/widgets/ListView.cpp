// ListView.cpp — 虚拟化列表实现.

#include <caelum/widgets/ListView.hpp>

#include <caelum/UITemplateEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace caelum::ui {

ListView::ListView()
{
    setAcceptEvents(true);
}

void ListView::setItems(std::vector<infra::SerdeADT> Items)
{
    this->Items = std::move(Items);
    rebuildFromItems();
}

void ListView::updateItem(size_t Index, infra::SerdeADT Item)
{
    if (Index >= Items.size())
    {
        return;
    }
    Items[Index] = std::move(Item);
    // 视口内 → 重建该项实例.
    if (Index >= FirstVisible && Index < FirstVisible + VisibleItems.size())
    {
        if (VisibleItems[Index - FirstVisible])
        {
            VisibleItems[Index - FirstVisible] = instantiateItemTemplate(TemplateId, Items[Index]);
        }
        invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
    }
}

void ListView::setItemTemplate(std::string Id)
{
    if (TemplateId == Id)
    {
        return;
    }
    TemplateId = std::move(Id);
    rebuildFromItems();
}

void ListView::setItemHeight(float Value)
{
    Value = std::max(0.0f, Value);
    if (ItemHeight == Value)
    {
        return;
    }
    ItemHeight = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ListView::setEstimatedItemHeight(float Value)
{
    Value = std::max(1.0f, Value);
    EstimatedItemHeight = Value;
}

void ListView::setSelectionMode(ESelectionMode Value)
{
    if (SelectionMode == Value)
    {
        return;
    }
    SelectionMode = Value;
    if (Value != ESelectionMode::Multiple && Selected.size() > 1)
    {
        Selected.resize(1);
    }
    invalidate(EInvalidationReason::Paint);
}

void ListView::setSelection(std::vector<size_t> Indices)
{
    Selected = std::move(Indices);
    invalidate(EInvalidationReason::Paint);
}

float ListView::rowHeight() const
{
    return ItemHeight > 0 ? ItemHeight : EstimatedItemHeight;
}

float ListView::rowOffset(size_t Index) const
{
    return static_cast<float>(Index) * rowHeight();
}

size_t ListView::indexAtOffset(float Offset) const
{
    return static_cast<size_t>(std::max(0.0f, Offset) / std::max(1e-3f, rowHeight()));
}

void ListView::setScrollOffset(float Value)
{
    float const Range = std::max(0.0f, static_cast<float>(Items.size()) * rowHeight() -
                                           (Vertical ? bounds().H : bounds().W));
    Value = std::clamp(Value, 0.0f, Range);
    if (ScrollOffset == Value)
    {
        return;
    }
    ScrollOffset = Value;
    invalidate(EInvalidationReason::IVisual);
}

void ListView::scrollToItem(size_t Index)
{
    Index = std::min(Index, Items.size());
    setScrollOffset(rowOffset(Index) - (Vertical ? bounds().H : bounds().W) * 0.5f);
}

void ListView::rebuildFromItems()
{
    ScrollOffset = 0;
    FirstVisible = 0;
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void ListView::rebuildVisibleWindow()
{
    Rect const B = bounds();
    float const Viewport = Vertical ? B.H : B.W;
    float const Row = rowHeight();
    size_t const NewFirst = indexAtOffset(ScrollOffset);
    size_t const NewCount = Row > 0 ? std::min(Items.size() - NewFirst,
                                               static_cast<size_t>(std::ceil(Viewport / Row)) + 2) : 0;
    // 回收池: 旧条目实例保留(超出上限的销毁), 复用经 rebind 重绑数据.
    for (auto& Item : VisibleItems)
    {
        if (Item && Pool.size() < MaxPoolSize)
        {
            Pool.push_back(std::move(Item));
        }
    }
    VisibleItems.clear();
    FirstVisible = NewFirst;
    VisibleCount = NewCount;
    VisibleItems.reserve(VisibleCount);
    for (size_t I = 0; I < VisibleCount; ++I)
    {
        size_t const ItemIndex = FirstVisible + I;
        if (ItemIndex >= Items.size())
        {
            VisibleItems.push_back(nullptr);
            continue;
        }
        std::unique_ptr<Widget> Item;
        if (!Pool.empty())
        {
            Item = std::move(Pool.back());
            Pool.pop_back();
            UIItemTemplateRegistry::instance().rebind(TemplateId, *Item, Items[ItemIndex]);
        }
        else
        {
            Item = instantiateItemTemplate(TemplateId, Items[ItemIndex]);
        }
        VisibleItems.push_back(std::move(Item));
    }
}

Vec2f ListView::onMeasure(MeasureConstraints Constraints) const
{
    return {Vertical ? 200.0f : std::min(200.0f, Constraints.MaxW),
            Vertical ? std::min(400.0f, Constraints.MaxH) : 60.0f};
}

void ListView::onArrange(Rect)
{
    // 偏移夹取(内容/视口变化后).
    Rect const B = bounds();
    float const Range = std::max(0.0f, static_cast<float>(Items.size()) * rowHeight() -
                                           (Vertical ? B.H : B.W));
    ScrollOffset = std::clamp(ScrollOffset, 0.0f, Range);
}

void ListView::arrangeChildren(Rect)
{
    if (VisibleItems.empty() || VisibleItems.size() != VisibleCount ||
        indexAtOffset(ScrollOffset) != FirstVisible)
    {
        rebuildVisibleWindow();
    }
    Rect const B = bounds();
    for (size_t I = 0; I < VisibleItems.size(); ++I)
    {
        if (!VisibleItems[I])
        {
            continue;
        }
        float const Start = rowOffset(FirstVisible + I) - ScrollOffset;
        if (Vertical)
        {
            VisibleItems[I]->arrange({0, Start, B.W, rowHeight()});
        }
        else
        {
            VisibleItems[I]->arrange({Start, 0, rowHeight(), B.H});
        }
    }
}

void ListView::paintChildren(PaintContext& Context) const
{
    Rect const B = bounds();
    Context.pushClip({0, 0, B.W, B.H});
    for (size_t I = 0; I < VisibleItems.size(); ++I)
    {
        if (VisibleItems[I])
        {
            // 选中底色(简化: 条目背景由主题绘制; 此处仅高亮).
            bool const IsSelected = std::find(Selected.begin(), Selected.end(), FirstVisible + I) !=
                                    Selected.end();
            if (IsSelected)
            {
                Rect const ItemBounds = VisibleItems[I]->bounds();
                Context.fillRect({ItemBounds.X, ItemBounds.Y, ItemBounds.W, ItemBounds.H},
                                 {0.25f, 0.45f, 0.85f, 0.25f});
            }
            VisibleItems[I]->paint(Context);
        }
    }
    Context.popClip();
}

Widget const* ListView::hitTestChildren(Point Position) const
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

void ListView::onPaint(PaintContext&) const
{
    // 背景透明(条目自绘; 主题底色后续接入).
}

EventReply ListView::onPointerWheel(UIPointerEvent const& Event, Point)
{
    float const Delta = Vertical ? Event.ScrollY : Event.ScrollX;
    if (Delta == 0)
    {
        return EventReplyUnhandled;
    }
    float const Before = ScrollOffset;
    setScrollOffset(ScrollOffset - Delta * 48.0f);
    return ScrollOffset != Before ? EventReplyHandled : EventReplyUnhandled;
}

EventReply ListView::onPointerClicked(UIPointerEvent const&, Point LocalPoint)
{
    if (SelectionMode == ESelectionMode::None)
    {
        return EventReplyUnhandled;
    }
    size_t const Index = FirstVisible + (Vertical
        ? static_cast<size_t>((LocalPoint.y() + ScrollOffset) / rowHeight())
        : static_cast<size_t>((LocalPoint.x() + ScrollOffset) / rowHeight()));
    if (Index >= Items.size())
    {
        return EventReplyUnhandled;
    }
    if (SelectionMode == ESelectionMode::Multiple)
    {
        auto It = std::find(Selected.begin(), Selected.end(), Index);
        if (It != Selected.end())
        {
            Selected.erase(It);
        }
        else
        {
            Selected.push_back(Index);
        }
    }
    else
    {
        Selected = {Index};
    }
    invokeWidgetHandler(*this, EWidgetEvent::SelectionChange, LocalPoint);
    invokeWidgetHandler(*this, EWidgetEvent::ItemClick, LocalPoint);
    invalidate(EInvalidationReason::Paint);
    return EventReplyHandled;
}

} // namespace caelum::ui
