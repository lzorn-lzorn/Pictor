// TreeView.cpp — 树形列表实现(扁平可见序列 + 展开状态).

#include <caelum/widgets/TreeView.hpp>

#include <caelum/PaintContext.hpp>
#include <caelum/FontService.hpp>
#include <caelum/TextLayoutEngine.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace caelum::ui {

TreeView::TreeView()
{
    setAcceptEvents(true);
}

void TreeView::setNodes(std::vector<TreeItemNode> Nodes)
{
    this->Nodes = std::move(Nodes);
    rebuildFlattened();
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void TreeView::setExpandedKeys(std::vector<std::string> Keys)
{
    std::unordered_set<std::string> KeySet(Keys.begin(), Keys.end());
    auto Apply = [&](auto&& Self, TreeItemNode& Node) -> void {
        if (KeySet.contains(Node.Id))
        {
            Node.Expanded = true;
        }
        for (TreeItemNode& Child : Node.Children)
        {
            Self(Self, Child);
        }
    };
    for (TreeItemNode& Node : Nodes)
    {
        Apply(Apply, Node);
    }
    rebuildFlattened();
    invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
}

void TreeView::setIndent(float Value)
{
    Value = std::max(0.0f, Value);
    if (Indent == Value)
    {
        return;
    }
    Indent = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TreeView::setRowHeight(float Value)
{
    Value = std::max(12.0f, Value);
    if (RowHeight == Value)
    {
        return;
    }
    RowHeight = Value;
    invalidate(EInvalidationReason::IVisual);
}

void TreeView::setSelectionMode(ESelectionMode Value)
{
    SelectionMode = Value;
    invalidate(EInvalidationReason::Paint);
}

void TreeView::rebuildFlattened()
{
    FlatRows.clear();
    auto Visit = [&](auto&& Self, TreeItemNode const& Node, int32_t Depth) -> void {
        FlatRows.push_back({&Node, Depth, !Node.Children.empty()});
        if (Node.Expanded)
        {
            for (TreeItemNode const& Child : Node.Children)
            {
                Self(Self, Child, Depth + 1);
            }
        }
    };
    for (TreeItemNode const& Node : Nodes)
    {
        Visit(Visit, Node, 0);
    }
}

bool TreeView::setExpanded(std::string_view Id, bool Expanded)
{
    auto Find = [&](auto&& Self, TreeItemNode& Node) -> TreeItemNode* {
        if (Node.Id == Id)
        {
            return &Node;
        }
        for (TreeItemNode& Child : Node.Children)
        {
            if (TreeItemNode* Found = Self(Self, Child))
            {
                return Found;
            }
        }
        return nullptr;
    };
    for (TreeItemNode& Node : Nodes)
    {
        if (TreeItemNode* Found = Find(Find, Node))
        {
            Found->Expanded = Expanded;
            rebuildFlattened();
            invalidate(EInvalidationReason::IVisual | EInvalidationReason::Paint);
            invokeWidgetHandler(*this, EWidgetEvent::Expand, Point{});
            return true;
        }
    }
    return false;
}

bool TreeView::isExpanded(std::string_view Id) const
{
    auto Find = [&](auto&& Self, TreeItemNode const& Node) -> TreeItemNode const* {
        if (Node.Id == Id)
        {
            return &Node;
        }
        for (TreeItemNode const& Child : Node.Children)
        {
            if (TreeItemNode const* Found = Self(Self, Child))
            {
                return Found;
            }
        }
        return nullptr;
    };
    for (TreeItemNode const& Node : Nodes)
    {
        if (TreeItemNode const* Found = Find(Find, Node))
        {
            return Found->Expanded;
        }
    }
    return false;
}

TreeItemNode* TreeView::nodeAtRow(size_t Index)
{
    if (Index >= FlatRows.size())
    {
        return nullptr;
    }
    return const_cast<TreeItemNode*>(FlatRows[Index].Node);
}

void TreeView::setScrollOffset(float Value)
{
    float const Range = std::max(0.0f, static_cast<float>(FlatRows.size()) * RowHeight - bounds().H);
    Value = std::clamp(Value, 0.0f, Range);
    if (ScrollOffset == Value)
    {
        return;
    }
    ScrollOffset = Value;
    invalidate(EInvalidationReason::IVisual);
}

std::vector<std::string> TreeView::validateStructure()
{
    std::vector<std::string> Errors;
    std::unordered_set<std::string> Ids;
    auto Visit = [&](auto&& Self, TreeItemNode const& Node) -> void {
        if (!Ids.insert(Node.Id).second)
        {
            Errors.push_back("tree: 节点 id 重复(\"" + Node.Id + "\")");
        }
        for (TreeItemNode const& Child : Node.Children)
        {
            Self(Self, Child);
        }
    };
    for (TreeItemNode const& Node : Nodes)
    {
        Visit(Visit, Node);
    }
    return Errors;
}

Vec2f TreeView::onMeasure(MeasureConstraints Constraints) const
{
    return {240.0f, std::min(480.0f, Constraints.MaxH)};
}

void TreeView::onArrange(Rect)
{
    float const Range = std::max(0.0f, static_cast<float>(FlatRows.size()) * RowHeight - bounds().H);
    ScrollOffset = std::clamp(ScrollOffset, 0.0f, Range);
}

void TreeView::onPaint(PaintContext& Context) const
{
    Rect const B = bounds();
    Context.pushClip({0, 0, B.W, B.H});
    // 可见行窗口.
    int32_t const FirstRow = static_cast<int32_t>(ScrollOffset / RowHeight);
    int32_t const RowCount = static_cast<int32_t>(std::ceil(B.H / RowHeight)) + 1;
    for (int32_t R = FirstRow; R < FirstRow + RowCount && R >= 0 &&
         static_cast<size_t>(R) < FlatRows.size(); ++R)
    {
        FlatRow const& Row = FlatRows[static_cast<size_t>(R)];
        float const Y = static_cast<float>(R) * RowHeight - ScrollOffset;
        // 选中底色.
        bool const IsSelected = std::find(SelectedIds.begin(), SelectedIds.end(), Row.Node->Id) !=
                                SelectedIds.end();
        if (IsSelected)
        {
            Context.fillRect({0, Y, B.W, RowHeight}, {0.25f, 0.45f, 0.85f, 0.25f});
        }
        // 折叠箭头(有子节点时).
        float const X = 8.0f + Row.Depth * Indent;
        if (Row.HasChildren)
        {
            Point Arrow[3];
            if (Row.Node->Expanded)
            {
                Arrow[0] = Point{X, Y + RowHeight * 0.3f};
                Arrow[1] = Point{X + 8.0f, Y + RowHeight * 0.3f};
                Arrow[2] = Point{X + 4.0f, Y + RowHeight * 0.62f};
            }
            else
            {
                Arrow[0] = Point{X, Y + RowHeight * 0.3f};
                Arrow[1] = Point{X, Y + RowHeight * 0.7f};
                Arrow[2] = Point{X + 6.0f, Y + RowHeight * 0.5f};
            }
            Context.fillPath(Arrow, {0.7f, 0.7f, 0.75f, 1});
        }
        // 标签.
        auto Engine = FontService::self().createTextLayoutEngine();
        Engine->setText(Row.Node->Label);
        Engine->setFontSize(14.0f);
        Engine->setColor({0.9f, 0.92f, 0.95f, 1});
        Engine->setMaxWidth(std::max(0.0f, B.W - X - 18.0f));
        Context.pushTransform(Transform{1, 0, 0, 1, X + 16.0f, Y + (RowHeight - Engine->measure().y()) * 0.5f});
        Engine->paint(Context);
        Context.popTransform();
    }
    Context.popClip();
}

EventReply TreeView::onPointerWheel(UIPointerEvent const& Event, Point)
{
    if (Event.ScrollY == 0)
    {
        return EventReplyUnhandled;
    }
    float const Before = ScrollOffset;
    setScrollOffset(ScrollOffset - Event.ScrollY * 48.0f);
    return ScrollOffset != Before ? EventReplyHandled : EventReplyUnhandled;
}

EventReply TreeView::onPointerClicked(UIPointerEvent const&, Point LocalPoint)
{
    int32_t const Row = static_cast<int32_t>((LocalPoint.y() + ScrollOffset) / RowHeight);
    if (Row < 0 || static_cast<size_t>(Row) >= FlatRows.size())
    {
        return EventReplyUnhandled;
    }
    FlatRow const& Flat = FlatRows[static_cast<size_t>(Row)];
    float const X = 8.0f + Flat.Depth * Indent;
    // 折叠箭头区域 → 展开/折叠.
    if (Flat.HasChildren && LocalPoint.x() >= X && LocalPoint.x() < X + 16.0f)
    {
        setExpanded(Flat.Node->Id, !Flat.Node->Expanded);
        return EventReplyHandled;
    }
    if (SelectionMode == ESelectionMode::None)
    {
        return EventReplyUnhandled;
    }
    if (SelectionMode == ESelectionMode::Multiple)
    {
        auto It = std::find(SelectedIds.begin(), SelectedIds.end(), Flat.Node->Id);
        if (It != SelectedIds.end())
        {
            SelectedIds.erase(It);
        }
        else
        {
            SelectedIds.push_back(Flat.Node->Id);
        }
    }
    else
    {
        SelectedIds = {Flat.Node->Id};
    }
    invokeWidgetHandler(*this, EWidgetEvent::Select, LocalPoint);
    invalidate(EInvalidationReason::Paint);
    return EventReplyHandled;
}

} // namespace caelum::ui
