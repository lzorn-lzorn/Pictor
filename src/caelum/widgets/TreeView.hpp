// TreeView.hpp — 树形列表(规格 TreeView): 展开/折叠 + 缩进 + 选择.

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/widgets/ListView.hpp>

#include <memory>
#include <string>
#include <vector>

namespace caelum::ui {

// 树节点(静态初始数据; 运行时数据由 API 注入).
struct TreeItemNode {
    std::string Id;
    std::string Label;
    bool Expanded{true};
    std::vector<TreeItemNode> Children;
};

class PICTOR_CORE_API TreeView : public Widget
{
public:
    TreeView();

    // 静态初始树(节点 id 树内必须唯一, 否则加载校验错误).
    void setNodes(std::vector<TreeItemNode> Nodes);
    [[nodiscard]] std::vector<TreeItemNode> const& nodes() const noexcept { return Nodes; }

    // 默认展开的节点 id.
    void setExpandedKeys(std::vector<std::string> Keys);

    void setIndent(float Value);
    [[nodiscard]] float indent() const noexcept { return Indent; }
    void setRowHeight(float Value);
    [[nodiscard]] float rowHeight() const noexcept { return RowHeight; }
    void setSelectionMode(ESelectionMode Value);
    [[nodiscard]] ESelectionMode selectionMode() const noexcept { return SelectionMode; }

    // 展开/折叠(id; 未找到返回 false).
    bool setExpanded(std::string_view Id, bool Expanded);
    [[nodiscard]] bool isExpanded(std::string_view Id) const;

    void setScrollOffset(float Value);
    [[nodiscard]] float scrollOffset() const noexcept { return ScrollOffset; }

    // 结构校验(节点 id 唯一).
    [[nodiscard]] std::vector<std::string> validateStructure() override;

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;

private:
    // 展开后的扁平可见序列(行).
    void rebuildFlattened();
    struct FlatRow {
        TreeItemNode const* Node{nullptr};
        int32_t Depth{0};
        bool HasChildren{false};
    };
    // 行高/偏移.
    [[nodiscard]] float rowOffset(size_t Index) const { return static_cast<float>(Index) * RowHeight; }
    // 命中行 → 节点.
    [[nodiscard]] TreeItemNode* nodeAtRow(size_t Index);

    std::vector<TreeItemNode> Nodes;
    float Indent{16};
    float RowHeight{28};
    ESelectionMode SelectionMode{ESelectionMode::Single};
    float ScrollOffset{0};
    std::vector<FlatRow> FlatRows;
    std::vector<std::string> SelectedIds;
};

} // namespace caelum::ui
