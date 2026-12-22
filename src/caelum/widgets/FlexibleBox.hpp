// FlexibleBox.hpp — 一维 Flex 容器(参考实现 FlexibleBox/HBox/VBox 的直译).
//
// FlexibleBox: 依据主轴/交叉轴/方向/间距/对齐做一维自动布局(§3.2b);
// HorizontalBox/VerticalBox 固定主轴方向.

#pragma once

#include <caelum/layout/FlexibleLayout.hpp>
#include <caelum/layout/Slot.hpp>
#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

class FlexibleBox : public PanelWidget
{
public:
    FlexibleBox() = default;

    void setDirection(EFlexDirection Value) noexcept;
    EFlexDirection direction() const noexcept { return Layout.Direction; }

    void setMainAxisAlignment(EMainAxisAlignment Value) noexcept;
    EMainAxisAlignment mainAxisAlignment() const noexcept { return Layout.MainAxisAlignment; }

    void setCrossAxisAlignment(ECrossAxisAlignment Value) noexcept;
    ECrossAxisAlignment crossAxisAlignment() const noexcept { return Layout.CrossAxisAlignment; }

    void setSpacing(float Value);
    float spacing() const noexcept { return Layout.Spacing; }

    // 主轴空间不足策略: Clip 裁剪(默认) / Shrink 收缩.
    void setOverflow(EFlexOverflow Value) noexcept;
    EFlexOverflow overflow() const noexcept { return Layout.Overflow; }

    // 添加子控件并返回其插槽, 便于配置 grow/basis/shrink/alignSelf/margin.
    FlexibleSlot& addChild(std::unique_ptr<Widget> Child);
    FlexibleSlot& childSlot(size_t Index);
    FlexibleSlot const& childSlot(size_t Index) const;

protected:
    explicit FlexibleBox(EFlexDirection Direction);

    std::unique_ptr<PanelSlot> createSlot(std::unique_ptr<Widget> Child) override;
    Vec2f onMeasure(MeasureConstraints Constraints) const override;
    void arrangeChildren(Rect Content) override;

private:
    FlexibleLayout Layout;
    // 插槽指针集合复用缓冲(评审 P2-10: 布局路径零分配).
    mutable std::vector<FlexibleSlot const*> measureSlots;
    std::vector<FlexibleSlot*> arrangeSlots;
};

class HorizontalBox : public FlexibleBox
{
public:
    HorizontalBox() : FlexibleBox(EFlexDirection::Row) {}
};

class VerticalBox : public FlexibleBox
{
public:
    VerticalBox() : FlexibleBox(EFlexDirection::Column) {}
};

} // namespace caelum::ui
