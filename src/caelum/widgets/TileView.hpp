// TileView.hpp — 瓦片网格列表(规格 TileView).

#pragma once
#include <infra/common/Export.hpp>
#include <infra/serde/SerdeADT.hpp>

#include <caelum/widgets/ListView.hpp>

#include <memory>
#include <string>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API TileView : public Widget
{
public:
    TileView();

    void setItems(std::vector<infra::SerdeADT> Items);
    [[nodiscard]] size_t itemCount() const noexcept { return Items.size(); }
    void setItemTemplate(std::string Id);
    [[nodiscard]] std::string const& itemTemplate() const noexcept { return TemplateId; }
    void setTileSize(Vec2f Value);
    [[nodiscard]] Vec2f tileSize() const noexcept { return TileSize; }
    void setColumns(int32_t Value) noexcept { Columns = Value; }
    [[nodiscard]] int32_t columns() const noexcept { return Columns; }
    void setSpacing(float Value);
    [[nodiscard]] float spacing() const noexcept { return Spacing; }
    void setSelectionMode(ESelectionMode Value);
    [[nodiscard]] ESelectionMode selectionMode() const noexcept { return SelectionMode; }
    void setScrollOffset(float Value);
    [[nodiscard]] float scrollOffset() const noexcept { return ScrollOffset; }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void arrangeChildren(Rect LocalContent) override;
    void paintChildren(PaintContext& Context) const override;
    Widget const* hitTestChildren(Point Position) const override;
    [[nodiscard]] bool shouldClipSelf() const noexcept override { return true; }
    EventReply onPointerWheel(UIPointerEvent const& Event, Point LocalPoint) override;
    EventReply onPointerClicked(UIPointerEvent const& Event, Point LocalPoint) override;

private:
    [[nodiscard]] int32_t effectiveColumns() const;
    void rebuildVisible();

    std::vector<infra::SerdeADT> Items;
    std::string TemplateId;
    Vec2f TileSize{128, 128};
    int32_t Columns{0};
    float Spacing{8};
    ESelectionMode SelectionMode{ESelectionMode::Single};
    float ScrollOffset{0};
    std::vector<std::unique_ptr<Widget>> VisibleItems;
    std::vector<std::unique_ptr<Widget>> Pool;   // 回收池(rebind 复用)
    static constexpr size_t MaxPoolSize = 64;
    size_t FirstVisible{0};
    int32_t VisibleCols{1};
};

} // namespace caelum::ui
