// Slot.hpp — 插槽家族(参考实现 Slot.hpp 的直译 + 设计文档 §2.1 对齐).
//
// 所有权模型: 容器拥有插槽, 插槽独占其子控件; 反向指针仅用于观察,
// 不拥有对象。子控件脱离时丢弃与父容器相关的布局元数据。
// Slot 家族: PanelSlot(锚点/自动尺寸) → LeafSlot(内边距/对齐)、
// FlexibleSlot(grow/basis/shrink/alignSelf/margin)、CanvasSlot(锚点/Z 序)。
// 评审修复: TakeChild 返回 DetachedWidget(派发中延迟析构, P0-1);
// 挂接时把根销毁队列下发给子树; AsPanelSlot 替换 dynamic_cast(P2-6).

#pragma once

#include <caelum/Layout.hpp>

#include <memory>
#include <optional>

namespace caelum::ui {

class Widget;
class PanelSlot;

// 延迟销毁相关(定义见 Widget.hpp / impl/DestroyQueue.hpp; 评审 P0-1).
struct WidgetDestroyQueue;
struct WidgetDeleter;
// 已脱离控件: 删除器在派发期间把对象转入根延迟销毁队列.
using DetachedWidget = std::unique_ptr<Widget, WidgetDeleter>;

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

    // 脱离子控件(所有权移出; 派发期间由删除器延迟析构, 评审 P0-1).
    DetachedWidget TakeChild() noexcept;

    // 无 RTTI 的插槽族下行(评审 P2-6): PanelSlot 覆盖返回自身.
    virtual PanelSlot* AsPanelSlot() noexcept { return nullptr; }
    virtual PanelSlot const* AsPanelSlot() const noexcept { return nullptr; }

protected:
    // 校验: 子控件非空、未挂接、不构成环(参考实现原样);
    // 挂接时从树顶继承销毁队列(评审 P0-1).
    Slot(Widget& Parent, std::unique_ptr<Widget> Child);
    template<class D>
    Slot(Widget& Parent, std::unique_ptr<Widget, D> Child)
        : Slot(Parent, std::unique_ptr<Widget>(Child.release()))
    {
    }

private:
    Widget* Parent;
    std::unique_ptr<Widget> Child;
};

class PanelSlot : public Slot
{
public:
    PanelSlot(Widget& Parent, std::unique_ptr<Widget> Child);
    template<class D>
    PanelSlot(Widget& Parent, std::unique_ptr<Widget, D> Child)
        : PanelSlot(Parent, std::unique_ptr<Widget>(Child.release()))
    {
    }

    void SetLayout(Layout const& Value);
    Layout const& GetLayout() const noexcept { return Anchor; }
    bool HasLayout() const noexcept { return HasAnchor; }
    void ClearLayout() noexcept;

    void SetAutoSize(bool Value) noexcept;
    bool IsAutoSize() const noexcept { return EnableAutoSize; }

    // 通用面板无显式 Z 序(返回 0 = 按添加顺序); CanvasSlot 覆盖为自身 Z 序.
    virtual int GetZOrder() const noexcept { return 0; }

    PanelSlot* AsPanelSlot() noexcept override { return this; }
    PanelSlot const* AsPanelSlot() const noexcept override { return this; }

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
    template<class D>
    LeafSlot(Widget& Parent, std::unique_ptr<Widget, D> Child)
        : LeafSlot(Parent, std::unique_ptr<Widget>(Child.release()))
    {
    }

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
    template<class D>
    FlexibleSlot(Widget& Parent, std::unique_ptr<Widget, D> Child)
        : FlexibleSlot(Parent, std::unique_ptr<Widget>(Child.release()))
    {
    }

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
