// ListView.hpp — 虚拟化列表(规格 ListView): 视口窗口 + 条目回收复用.
//
// 数据: items 只是静态初始数据; 运行时数据一律由代码 API 注入. 条目控件
// 经 UIItemTemplateRegistry 按 item_template 实例化, "${field.path}" 绑定
// 数据项字段. 只实例化视口内条目 + 回收池(稳态零分配).

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/widgets/Widget.hpp>

#include <memory>
#include <string>
#include <vector>

namespace caelum::ui {

// 选择模式(规格 SelectionMode).
enum class ESelectionMode : uint8_t {
    None,
    Single,
    Multiple,
};

class PICTOR_CORE_API ListView : public Widget
{
public:
    ListView();

    // ---- 数据 ----
    void setItems(std::vector<infra::SerdeADT> Items);
    [[nodiscard]] size_t itemCount() const noexcept { return Items.size(); }
    void updateItem(size_t Index, infra::SerdeADT Item);

    // ---- 模板/几何 ----
    void setItemTemplate(std::string Id);
    [[nodiscard]] std::string const& itemTemplate() const noexcept { return TemplateId; }
    void setItemHeight(float Value);
    [[nodiscard]] float itemHeight() const noexcept { return ItemHeight; }
    void setEstimatedItemHeight(float Value);
    void setVertical(bool Value) noexcept { Vertical = Value; }
    // 视口外预渲染项数(规格 overscan; 当前存储, 窗口固定 +2).
    void setOverscan(int32_t Value) noexcept { Overscan = Value; }
    [[nodiscard]] int32_t overscan() const noexcept { return Overscan; }

    // ---- 选择 ----
    void setSelectionMode(ESelectionMode Value);
    [[nodiscard]] ESelectionMode selectionMode() const noexcept { return SelectionMode; }
    void setSelection(std::vector<size_t> Indices);
    [[nodiscard]] std::vector<size_t> const& selection() const noexcept { return Selected; }

    // ---- 滚动 ----
    void setScrollOffset(float Value);
    [[nodiscard]] float scrollOffset() const noexcept { return ScrollOffset; }
    void scrollToItem(size_t Index);

    [[nodiscard]] size_t firstVisibleIndex() const noexcept { return FirstVisible; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void onArrange(Rect LocalContent) override;
    void onPaint(PaintContext& Context) const override;
    void arrangeChildren(Rect LocalContent) override;
    void paintChildren(PaintContext& Context) const override;
    Widget const* hitTestChildren(Point Position) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;

private:
    // 重建可见窗口(条目实例化/复用; 冷路径).
    void rebuildVisibleWindow();
    // 条目行高(固定或估算).
    [[nodiscard]] float rowHeight() const;
    // 索引 → 行起点偏移.
    [[nodiscard]] float rowOffset(size_t Index) const;
    // 偏移 → 索引.
    [[nodiscard]] size_t indexAtOffset(float Offset) const;
    void rebuildFromItems();

    std::vector<infra::SerdeADT> Items;
    std::string TemplateId;
    float ItemHeight{0};
    float EstimatedItemHeight{32};
    bool Vertical{true};
    int32_t Overscan{4};
    ESelectionMode SelectionMode{ESelectionMode::Single};
    std::vector<size_t> Selected;
    float ScrollOffset{0};
    size_t FirstVisible{0};

    // 视口窗口内的条目实例(索引对齐 FirstVisible).
    std::vector<std::unique_ptr<Widget>> VisibleItems;
    size_t VisibleCount{0};
    // 条目回收池(rebind 复用; 滚动稳态零实例化).
    std::vector<std::unique_ptr<Widget>> Pool;
    static constexpr size_t MaxPoolSize = 64;
};

} // namespace caelum::ui
