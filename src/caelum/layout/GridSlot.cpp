// GridSlot.cpp — 网格插槽实现.

#include <caelum/layout/GridSlot.hpp>
#include <caelum/widgets/Widget.hpp>   // unique_ptr<Widget> 析构需完整类型

namespace caelum::ui {

GridSlot::GridSlot(Widget& Parent, std::unique_ptr<Widget> Child)
    : PanelSlot(Parent, std::move(Child))
{
}

} // namespace caelum::ui
