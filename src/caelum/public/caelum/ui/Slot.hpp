// Slot.hpp — 插槽家族(参考实现 Slot.hpp 的直译 + 设计文档 §2.1 对齐).
//
// 所有权模型: 容器拥有插槽, 插槽独占其子控件; 反向指针仅用于观察,
// 不拥有对象。子控件脱离时丢弃与父容器相关的布局元数据。
// Slot 家族: PanelSlot(锚点/自动尺寸) → LeafSlot(内边距/对齐)、
// FlexibleSlot(grow/basis/shrink/alignSelf/margin)、CanvasSlot(锚点/Z 序)。

#pragma once

#include <caelum/ui/Layout.hpp>

#include <memory>
#include <optional>

namespace caelum::ui {

class Widget;

class Slot : public IVisual
{
public:
    ~Slot() override;
    Slot(Slot const&) = delete;
    Slot& operator=(Slot const&) = delete;

    Widget* GetChild() noexcept { return Child.get(); }
    Widget const* GetChild() const noexcept { return Child.get(); }
    Widget* GetParent() noexcept { return Parent; }
    Widget const* GetParent() const noexcept { return Parent; }
    std::unique_ptr<Widget> TakeChild() noexcept;

protected:
    // 校验: 子控件非空、未挂接、不构成环(参考实现原样).
    Slot(Widget& Parent, std::unique_ptr<Widget> Child);

private:
    Widget* Parent;
    std::unique_ptr<Widget> Child;
};

class PanelSlot : public Slot
{
public:
    PanelSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    void SetLayout(Layout const& Value);
    Layout const& GetLayout() const noexcept { return Anchor; }
    bool HasLayout() const noexcept { return HasAnchor; }
    void ClearLayout() noexcept;

    void SetAutoSize(bool Value) noexcept;
    bool IsAutoSize() const noexcept { return EnableAutoSize; }

    // 通用面板无显式 Z 序(返回 0 = 按添加顺序); CanvasSlot 覆盖为自身 Z 序.
    virtual int GetZOrder() const noexcept { return 0; }

    Vec2f Measure(MeasureConstraints Constraints) const override;
    void Arrange(Rect ParentContent) override;

private:
    Layout Anchor{};
    bool HasAnchor{};
    bool EnableAutoSize{};
};

// 旧式锚点布局优先于对齐布局; 设置内边距/对齐后启用对齐布局分配(参考语义).
class LeafSlot : public PanelSlot
{
public:
    LeafSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    void SetPadding(Padding Value);
    Padding GetPadding() const noexcept { return Insets; }
    void SetHorizontalAlignment(EAlignment Value);
    EAlignment GetHorizontalAlignment() const noexcept { return Horizontal; }
    void SetVerticalAlignment(EAlignment Value);
    EAlignment GetVerticalAlignment() const noexcept { return Vertical; }
    void SetLayoutEnabled(bool Value) noexcept;
    bool IsLayoutEnabled() const noexcept { return LayoutEnabled; }

    Vec2f Measure(MeasureConstraints Constraints) const override;
    void Arrange(Rect ParentContent) override;

private:
    Padding Insets{};
    EAlignment Horizontal{EAlignment::Fill};
    EAlignment Vertical{EAlignment::Fill};
    bool LayoutEnabled{};
};

// FlexibleBox 的插槽: 持有每个子项的一维 flex 配置(§3.2b).
class FlexibleSlot : public PanelSlot
{
public:
    FlexibleSlot(Widget& Parent, std::unique_ptr<Widget> Child);

    // 主轴拉伸权重; 0 表示不拉伸(默认).
    void SetFlexGrow(float Value) noexcept { FlexGrow_ = Value; }
    float GetFlexGrow() const noexcept { return FlexGrow_; }

    // 主轴基准尺寸; 0 表示自动(依据子项测量结果).
    void SetFlexBasis(float Value) noexcept { FlexBasis_ = Value; }
    float GetFlexBasis() const noexcept { return FlexBasis_; }

    // 主轴收缩权重; 空间不足且容器 Overflow=Shrink 时按权重收缩(默认 1).
    void SetFlexShrink(float Value) noexcept { FlexShrink_ = Value; }
    float GetFlexShrink() const noexcept { return FlexShrink_; }

    // 覆盖容器的交叉轴对齐; 空表示跟随容器设置.
    void SetAlignSelf(std::optional<ECrossAxisAlignment> Value) noexcept { AlignSelf_ = Value; }
    std::optional<ECrossAxisAlignment> GetAlignSelf() const noexcept { return AlignSelf_; }

    // 子项四周的额外间距.
    void SetMargin(Margin Value) noexcept { Margin_ = Value; }
    Margin const& GetMargin() const noexcept { return Margin_; }

private:
    float FlexGrow_{0};
    float FlexBasis_{0};
    float FlexShrink_{1};
    std::optional<ECrossAxisAlignment> AlignSelf_;
    Margin Margin_;
};

} // namespace caelum::ui
