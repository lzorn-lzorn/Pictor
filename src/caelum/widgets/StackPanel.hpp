// StackPanel.hpp — 覆盖层面板 + 插槽(规格 StackPanel/StackSlot).
//
// 子控件按各自 offset(相对父左上, 落在自身 pivot 处)+ zorder 自由层叠;
// 是 CanvasSlot 的退化特化(无锚点/拉伸).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class StackPanel;

class PICTOR_CORE_API StackSlot : public PanelSlot
{
public:
    StackSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    // 相对父左上偏移(落在子控件 pivot 处).
    void setOffset(Vec2f Value);
    [[nodiscard]] Vec2f offset() const noexcept { return Offset; }

    // 自身对齐点(归一化 0..1).
    void setPivot(Vec2f Value);
    [[nodiscard]] Vec2f pivot() const noexcept { return Pivot; }

    // 同级 Z 序(大者后画/先命中).
    void setZOrder(int32_t Value) noexcept;
    int zOrder() const noexcept override;

private:
    Vec2f Offset{};
    Vec2f Pivot{0.5f, 0.5f};
    int32_t ZOrder{0};
};

class PICTOR_CORE_API StackPanel : public PanelWidget
{
public:
    StackPanel() = default;

    StackSlot& addChildToStack(std::unique_ptr<Widget> Child);

protected:
    std::unique_ptr<PanelSlot> createSlot(std::unique_ptr<Widget> Child) override;
    void arrangeChildren(Rect Content) override;
};

} // namespace caelum::ui
