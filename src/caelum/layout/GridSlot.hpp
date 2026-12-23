// GridSlot.hpp — 网格插槽(规格 GridSlot): 行/列/跨度.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/layout/Slot.hpp>

namespace caelum::ui {

class PICTOR_CORE_API GridSlot : public PanelSlot
{
public:
    GridSlot(Widget& Parent, std::unique_ptr<Widget> Child);
    template<class D>
    GridSlot(Widget& Parent, std::unique_ptr<Widget, D> Child)
        : GridSlot(Parent, std::unique_ptr<Widget>(Child.release()))
    {
    }

    void setRow(int32_t Value) noexcept { Row = Value; }
    [[nodiscard]] int32_t row() const noexcept { return Row; }
    void setColumn(int32_t Value) noexcept { Column = Value; }
    [[nodiscard]] int32_t column() const noexcept { return Column; }
    void setRowSpan(int32_t Value) noexcept { RowSpan = Value; }
    [[nodiscard]] int32_t rowSpan() const noexcept { return RowSpan; }
    void setColumnSpan(int32_t Value) noexcept { ColumnSpan = Value; }
    [[nodiscard]] int32_t columnSpan() const noexcept { return ColumnSpan; }

private:
    int32_t Row{0};
    int32_t Column{0};
    int32_t RowSpan{1};
    int32_t ColumnSpan{1};
};

} // namespace caelum::ui
