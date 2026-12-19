// FlexibleLayout.hpp — 一维 Flex 布局引擎(参考实现 FlexibleLayout 的直译,
// 设计文档 §3.2b 语义规格: 除 wrap 外全覆盖).
//
// 方向/对齐枚举见 UiTypes.hpp.

#pragma once

#include <caelum/ui/Layout.hpp>

#include <vector>

namespace caelum::ui {

class FlexibleSlot;

// FlexibleBox 的一维布局计算引擎: measure/arrange 统一计算各子项尺寸与位置.
class FlexibleLayout : public ILayout
{
public:
    EFlexDirection Direction{EFlexDirection::Row};
    EMainAxisAlignment MainAxisAlignment{EMainAxisAlignment::Start};
    ECrossAxisAlignment CrossAxisAlignment{ECrossAxisAlignment::Stretch};
    EFlexOverflow Overflow{EFlexOverflow::Clip};
    float Spacing{0};

    void Validate() const override;

    // 容器自然尺寸: 主轴为各子项主轴尺寸之和(加间距), 交叉轴取子项最大值.
    Vec2f Measure(std::vector<FlexibleSlot const*> const& Slots, MeasureConstraints Constraints) const;
    // 依据 Content 计算每个子项外接矩形并排布.
    void Arrange(std::vector<FlexibleSlot*> const& Slots, Rect Content) const;

private:
    [[nodiscard]] bool IsHorizontal() const noexcept;
    [[nodiscard]] bool IsReverse() const noexcept;
};

} // namespace caelum::ui
