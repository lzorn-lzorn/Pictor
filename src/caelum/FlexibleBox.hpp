// FlexibleBox.hpp — 一维 Flex 容器(参考实现 FlexibleBox/HBox/VBox 的直译).
//
// FlexibleBox: 依据主轴/交叉轴/方向/间距/对齐做一维自动布局(§3.2b);
// HorizontalBox/VerticalBox 固定主轴方向.

#pragma once

#include <caelum/FlexibleLayout.hpp>
#include <caelum/Slot.hpp>
#include <caelum/Widget.hpp>

namespace caelum::ui {

class FlexibleBox : public PanelWidget
{
public:
    FlexibleBox() = default;

    void SetDirection(EFlexDirection Value) noexcept;
    EFlexDirection GetDirection() const noexcept { return Layout_.Direction; }

    void SetMainAxisAlignment(EMainAxisAlignment Value) noexcept;
    EMainAxisAlignment GetMainAxisAlignment() const noexcept { return Layout_.MainAxisAlignment; }

    void SetCrossAxisAlignment(ECrossAxisAlignment Value) noexcept;
    ECrossAxisAlignment GetCrossAxisAlignment() const noexcept { return Layout_.CrossAxisAlignment; }

    void SetSpacing(float Value);
    float GetSpacing() const noexcept { return Layout_.Spacing; }

    // 主轴空间不足策略: Clip 裁剪(默认) / Shrink 收缩.
    void SetOverflow(EFlexOverflow Value) noexcept;
    EFlexOverflow GetOverflow() const noexcept { return Layout_.Overflow; }

    // 添加子控件并返回其插槽, 便于配置 grow/basis/shrink/alignSelf/margin.
    FlexibleSlot& AddChild(std::unique_ptr<Widget> Child);
    FlexibleSlot& GetChildSlot(std::size_t Index);
    FlexibleSlot const& GetChildSlot(std::size_t Index) const;

protected:
    explicit FlexibleBox(EFlexDirection Direction);

    std::unique_ptr<PanelSlot> CreateSlot(std::unique_ptr<Widget> Child) override;
    Vec2f OnMeasure(MeasureConstraints Constraints) const override;
    void ArrangeChildren(Rect Content) override;

private:
    FlexibleLayout Layout_;
    // 插槽指针集合复用缓冲(评审 P2-10: 布局路径零分配).
    mutable std::vector<FlexibleSlot const*> MeasureSlots_;
    std::vector<FlexibleSlot*> ArrangeSlots_;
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
