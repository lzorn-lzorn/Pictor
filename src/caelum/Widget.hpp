// Widget.hpp — 控件树与对象模型(§2): 参考实现 Widget 内核的收编升级.
//
// 收编自参考实现: Slot 所有权模型 / 失效位传播 / 两遍布局 / 绘制栈 /
// 命中测试 / Leaf-Content-Panel 三形态.
// 本方案升级(v2 §3): 状态位由路由层唯一维护 / EVisibility 三态(Collapsed)
// / 测量缓存(约束+版本) / Z 序索引缓存 / UiId / 悬空防护钩子 /
// 结构变更通知(OnTreeStructureChanged / OnChildDetached).
// 评审修复: 延迟销毁(DetachedWidget/WidgetDeleter, P0-1)/ 局部重绘分段缓存
// (PaintSegment, P2-9)/ 通用子遍历(GetChildAt → FindById 与焦点链去 RTTI,
// P2-6/7)/ 局部坐标命中判定(ContainsLocalPoint, P2-4).

#pragma once

#include <caelum/Accessibility.hpp>
#include <caelum/DrawList.hpp>
#include <caelum/Events.hpp>
#include <caelum/Layout.hpp>
#include <caelum/PaintContext.hpp>
#include <caelum/Slot.hpp>

#include <caelum/StringId.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace caelum::ui {

class PaintContext;

// 延迟销毁队列(定义见 impl/DestroyQueue.hpp; 评审 P0-1).
struct WidgetDestroyQueue;

// 已脱离控件的自定义删除器: 派发期间析构 → 转入根队列延迟析构.
struct WidgetDeleter
{
    std::shared_ptr<WidgetDestroyQueue> Queue;
    void operator()(Widget* W) const noexcept;
};

class Widget : public IVisual
{
public:
    ~Widget() override;
    Widget(Widget const&) = delete;
    Widget& operator=(Widget const&) = delete;

    // ---- 身份与树 ----
    StringId GetId() const noexcept { return Id_; }
    void SetId(StringId Value) noexcept { Id_ = Value; }
    Widget* GetParent() noexcept { return ParentSlot_ ? ParentSlot_->GetParent() : nullptr; }
    Widget const* GetParent() const noexcept { return ParentSlot_ ? ParentSlot_->GetParent() : nullptr; }
    Slot* GetSlot() noexcept { return ParentSlot_; }
    Slot const* GetSlot() const noexcept { return ParentSlot_; }

    // ---- 可见性与状态 ----
    void SetVisibility(EVisibility Value) noexcept;
    EVisibility GetVisibility() const noexcept { return Visibility_; }
    bool IsVisible() const noexcept { return Visibility_ == EVisibility::Visible; }

    // 状态位: 路由层/焦点管理器唯一维护(§2.1); 派生控件经 OnStateChanged 响应.
    EWidgetState GetState() const noexcept { return State_; }
    bool IsHovered() const noexcept { return HasState(State_, EWidgetState::Hovered); }
    bool IsPressed() const noexcept { return HasState(State_, EWidgetState::Pressed); }
    bool IsFocused() const noexcept { return HasState(State_, EWidgetState::Focused); }
    void SetStateBits(EWidgetState Bits, bool Set);

    void SetEnabled(bool Value) noexcept;
    bool IsEnabled() const noexcept { return Enabled_; }
    // 祖先链生效状态(禁用继承).
    bool IsEffectivelyEnabled() const noexcept;

    // ---- 交互 ----
    // 为真时该控件自身可成为命中目标并接收事件; 为假时事件穿透给子控件.
    void SetAcceptEvents(bool Value) noexcept;
    bool IsAcceptEvents() const noexcept { return AcceptEvents_; }
    void SetFocusable(bool Value) noexcept;
    virtual bool IsFocusable() const noexcept { return Focusable_; }

    // ---- 透明度 / 渲染变换(仅影响渲染与命中, §2.1) ----
    void SetOpacity(float Value);
    float GetOpacity() const noexcept { return Opacity_; }
    // 为真时不被祖先区域裁剪(只被自身矩形裁剪), 可绘制到父区域之外.
    void SetEnableOuterRender(bool Value) noexcept;
    bool IsEnableOuterRender() const noexcept { return EnableOuterRender_; }
    RenderTransform const& GetRenderTransform() const noexcept { return RenderTransform_; }
    void SetRenderTransform(RenderTransform Value) noexcept;
    // @note 轴心归一化 (0..1), 角度弧度; 由 Slot 排列时同步锚点轴心/旋转.
    void SetPivot(Vec2f Value) noexcept;
    Vec2f GetPivot() const noexcept { return RenderTransform_.Pivot; }
    void SetRotation(float Value);
    float GetRotation() const noexcept { return RenderTransform_.Rotation; }

    // ---- 边界与布局参数 ----
    void SetBounds(Rect Value);
    Rect GetBounds() const noexcept { return Bounds_; }
    void SetLayout(Layout const& Value);
    Layout const& GetLayout() const noexcept;
    bool HasLayout() const noexcept;
    void ClearLayout() noexcept;
    // @note 仅由 Slot 在挂接/脱离时维护(挂接前的锚点暂存于此).
    void SetParentSlot(Slot* Parent) noexcept { ParentSlot_ = Parent; }
    std::optional<Layout> TakePendingAnchor() noexcept;
    void SetPendingAnchor(std::optional<Layout> Value) noexcept { PendingAnchor_ = std::move(Value); }
    void ClearPendingAnchor() noexcept { PendingAnchor_.reset(); }

    // ---- 布局(§3): 两遍模型 + 测量缓存 ----
    Vec2f Measure(MeasureConstraints Constraints) const final;
    void Arrange(Rect Bounds) final;
    // ---- 绘制(§4): 产出数据, 不碰 GPU; 消费 Paint 族失效(参考语义) ----
    void Paint(PaintContext& Context) const;
    virtual std::size_t GetChildCount() const noexcept { return 0; }
    // 通用子访问(评审 P2-6/7: 树遍历去 RTTI; 越界返回 nullptr).
    virtual Widget* GetChildAt(std::size_t Index) noexcept { (void)Index; return nullptr; }
    virtual Widget const* GetChildAt(std::size_t Index) const noexcept { (void)Index; return nullptr; }

    // ---- 失效(§3.3) ----
    void Invalidate(EInvalidationReason Reason) noexcept;
    EInvalidationReason GetInvalidationReason() const noexcept { return Invalidation_; }
    bool IsInvalidated(EInvalidationReason Reason = EInvalidationReason::All) const noexcept
    {
        return HasInvalidation(Invalidation_, Reason);
    }

    // ---- 命中测试 ----
    // Point 使用本控件的父坐标系(根控件即窗口逻辑坐标); 返回最深命中的可交互控件.
    Widget* HitTest(Point Point_);
    Widget const* HitTest(Point Point_) const;
    // 把窗口/父坐标系点换算为自身局部坐标(沿祖先链求逆, §4.3).
    Point LocalizePoint(Point Point_) const noexcept;
    // 悬空防护(§5.2): parent 链走回根 = 仍挂树.
    bool IsAttachedTo(Widget const* Root) const noexcept;

    // ---- 结构变更通知(悬空防护, §5.2) ----
    // 子控件销毁/脱离前由 Slot 通知; 沿父链到最顶后回调 OnChildDetached.
    void NotifyChildDetached(Widget const* Child) noexcept;

    // ---- 按 id 深度优先查找(热重载/序列化用, 冷路径; 通用遍历, 评审 P2-7) ----
    Widget* FindById(StringId Id) noexcept;
    Widget const* FindById(StringId Id) const noexcept;

    // ---- 输入钩子(目标阶段; EventReply::Handled 停止冒泡, §5.2) ----
    virtual EventReply OnPointerDown(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerUp(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerClicked(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerMoved(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerEnter(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerLeave(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnPointerWheel(UiPointerEvent const& Event, Point LocalPoint);
    virtual EventReply OnKeyDown(UiKeyEvent const& Event);
    virtual EventReply OnKeyUp(UiKeyEvent const& Event);
    virtual void OnDragStarted(UiDragEvent const&) {}

    // ---- 焦点 / 文本 / 无障碍 / 手柄 ----
    virtual void OnFocusGained() {}
    virtual void OnFocusLost() {}
    virtual ITextInputHandler* AsTextInputHandler() noexcept { return nullptr; }
    virtual void Describe(AccessibilityNode&) const {}
    [[nodiscard]] virtual ECursorShape GetCursorShape() const noexcept { return ECursorShape::Arrow; }
    [[nodiscard]] virtual bool PaintsFocusRing() const noexcept { return false; }

    // 半开区间命中判定(父坐标系下的自身矩形; 面板子遍历的门槛, §5.2).
    bool ContainsPoint(Point Point_) const noexcept;

    // ---- 延迟销毁队列(评审 P0-1) ----
    [[nodiscard]] std::shared_ptr<WidgetDestroyQueue> GetDestroyQueue() const noexcept
    {
        return DestroyQueue_;
    }
    void SetDestroyQueue(std::shared_ptr<WidgetDestroyQueue> Queue) noexcept
    {
        DestroyQueue_ = std::move(Queue);
    }

protected:
    Widget() = default;

    friend class Dispatcher;   // 路由层需要命中包含判定与局部判定(§5.2)
    friend class Slot;         // 挂接时下发销毁队列/根指针

    virtual Vec2f OnMeasure(MeasureConstraints Constraints) const;
    virtual void OnArrange(Rect LocalContent);
    virtual void OnPaint(PaintContext& Context) const;
    virtual void PaintChildren(PaintContext&) const {}
    virtual void ArrangeChildren(Rect) {}
    // 命中测试的孩子遍历(后添加的优先); Point 使用父坐标系.
    virtual Widget const* HitTestChildren(Point) const { return nullptr; }
    // 是否裁剪到自身边界(TextWidget 出界渲染时返回 false, §16).
    [[nodiscard]] virtual bool ShouldClipSelf() const noexcept { return true; }
    // 状态位变化钩子(§9.3 状态过渡与样式伪类的统一驱动点).
    virtual void OnStateChanged(EWidgetState OldState, EWidgetState NewState);
    // 失效到达本节点时的钩子(派生类持久化缓存失效信号; 失效位会被帧循环消费).
    virtual void OnInvalidated(EInvalidationReason Reason) { (void)Reason; }
    // 结构变更到达最顶控件(根)时的钩子: UiRoot 覆盖后转发路由层置 TreeDirty.
    virtual void OnTreeStructureChanged() {}
    // 子控件销毁/脱离到达最顶控件(根)时的钩子: UiRoot 覆盖后转发路由层即刻清缓存.
    virtual void OnChildDetached(Widget const* Child) { (void)Child; }

    // 局部坐标命中判定(自身矩形 [0,W)x[0,H); 评审 P2-4: 命中缓存与命中测试共用).
    [[nodiscard]] bool ContainsLocalPoint(Point Local) const noexcept
    {
        return Local.X >= 0 && Local.Y >= 0 &&
               Local.X < Bounds_.W && Local.Y < Bounds_.H;
    }

private:
    struct MeasureCacheEntry
    {
        bool Valid{false};
        std::uint32_t Version{0};
        MeasureConstraints Key{};
        Vec2f Desired{};
    };

    void ConsumeInvalidation(EInvalidationReason Reason) const noexcept;

protected:
    // 结构变更通知(§5.2): 走链到最顶后回调 OnTreeStructureChanged.
    void NotifyTreeStructureChanged() noexcept;

private:

    Rect Bounds_{};
    Slot* ParentSlot_{};
    std::optional<Layout> PendingAnchor_;
    EVisibility Visibility_{EVisibility::Visible};
    EWidgetState State_{EWidgetState::None};
    bool Enabled_{true};
    bool AcceptEvents_{false};
    bool Focusable_{false};
    bool EnableOuterRender_{false};
    float Opacity_{1.0f};
    RenderTransform RenderTransform_{};
    StringId Id_{};
    std::uint32_t MeasureVersion_{0};   // 布局相关失效 +1 → 测量缓存作废(§3.1)
    mutable EInvalidationReason Invalidation_{EInvalidationReason::All};
    mutable MeasureCacheEntry MeasureCache_{};
    std::shared_ptr<WidgetDestroyQueue> DestroyQueue_;   // 挂接时从根继承(评审 P0-1)
    mutable PaintSegment PaintCache_;                    // 局部重绘分段缓存(评审 P2-9)
};

// ---- 三形态(§2.1) ----
class LeafWidget : public Widget
{
public:
    std::size_t GetChildCount() const noexcept final { return 0; }

protected:
    void PaintChildren(PaintContext& Context) const final { (void)Context; }
    void ArrangeChildren(Rect LocalContent) final { (void)LocalContent; }
    Widget const* HitTestChildren(Point Point_) const final
    {
        (void)Point_;
        return nullptr;
    }
};

class ContentWidget : public Widget
{
public:
    std::size_t GetChildCount() const noexcept final { return ChildSlot_ ? 1 : 0; }
    Widget* GetChild() noexcept { return ChildSlot_ ? ChildSlot_->GetChild() : nullptr; }
    Widget const* GetChild() const noexcept { return ChildSlot_ ? ChildSlot_->GetChild() : nullptr; }
    LeafSlot* GetChildSlot() noexcept { return ChildSlot_.get(); }
    LeafSlot const* GetChildSlot() const noexcept { return ChildSlot_.get(); }

    Widget* GetChildAt(std::size_t Index) noexcept final { return Index == 0 ? GetChild() : nullptr; }
    Widget const* GetChildAt(std::size_t Index) const noexcept final { return Index == 0 ? GetChild() : nullptr; }

    // 启用 Fill 填充分配(参考语义).
    LeafSlot& AddSlot(std::unique_ptr<Widget> Child) { return AddSlotImpl(std::move(Child)); }
    template<class D>
    LeafSlot& AddSlot(std::unique_ptr<Widget, D> Child)
    {
        return AddSlotImpl(std::unique_ptr<Widget>(Child.release()));
    }
    void SetChild(std::unique_ptr<Widget> Child) { SetChildImpl(std::move(Child)); }
    template<class D>
    void SetChild(std::unique_ptr<Widget, D> Child)
    {
        SetChildImpl(std::unique_ptr<Widget>(Child.release()));
    }
    DetachedWidget TakeChild() noexcept;

protected:
    Vec2f OnMeasure(MeasureConstraints Constraints) const override;
    void PaintChildren(PaintContext& Context) const final;
    void ArrangeChildren(Rect LocalContent) final;
    Widget const* HitTestChildren(Point Point_) const final;

private:
    LeafSlot& AddSlotImpl(std::unique_ptr<Widget> Child);
    void SetChildImpl(std::unique_ptr<Widget> Child);

    std::unique_ptr<LeafSlot> ChildSlot_;
};

class PanelWidget : public Widget
{
public:
    using Widget::GetSlot;

    std::size_t GetChildCount() const noexcept final;
    std::size_t GetSlotCount() const noexcept { return Slots_.size(); }

    PanelSlot& AddSlot(std::unique_ptr<Widget> Child) { return AddSlotImpl(std::move(Child)); }
    template<class D>
    PanelSlot& AddSlot(std::unique_ptr<Widget, D> Child)
    {
        return AddSlotImpl(std::unique_ptr<Widget>(Child.release()));
    }
    Widget& AddChild(std::unique_ptr<Widget> Child) { return AddChildImpl(std::move(Child)); }
    template<class D>
    Widget& AddChild(std::unique_ptr<Widget, D> Child)
    {
        return AddChildImpl(std::unique_ptr<Widget>(Child.release()));
    }

    Widget& GetChild(std::size_t Index);
    Widget const& GetChild(std::size_t Index) const;
    PanelSlot& GetChildSlot(std::size_t Index);
    PanelSlot const& GetChildSlot(std::size_t Index) const;
    // 按包含空插槽的索引访问插槽; 子控件索引则跳过空插槽(参考语义).
    PanelSlot& GetSlot(std::size_t Index);
    PanelSlot const& GetSlot(std::size_t Index) const;
    PanelSlot* GetSlotForChild(Widget const& Child) noexcept;
    PanelSlot const* GetSlotForChild(Widget const& Child) const noexcept;

    Widget* GetChildAt(std::size_t Index) noexcept final;
    Widget const* GetChildAt(std::size_t Index) const noexcept final;

    DetachedWidget TakeChild(std::size_t Index);
    void RemoveSlot(std::size_t Index);
    // 清空全部子控件(根析构前调用, 保证回调时路由层仍存活).
    void ClearChildren();

protected:
    // 子插槽工厂; CanvasPanel 覆盖为 CanvasSlot, FlexibleBox 覆盖为 FlexibleSlot.
    virtual std::unique_ptr<PanelSlot> CreateSlot(std::unique_ptr<Widget> Child);
    Vec2f OnMeasure(MeasureConstraints Constraints) const override;
    void PaintChildren(PaintContext& Context) const final;
    void ArrangeChildren(Rect LocalContent) override;
    Widget const* HitTestChildren(Point Point_) const final;
    // 子顺序/Z 序失效到达本节点 → Z 序索引缓存重建(§4.4; 失效位会被帧消费,
    // 因此缓存脏标记必须持久化).
    void OnInvalidated(EInvalidationReason Reason) override
    {
        if (HasInvalidation(Reason, EInvalidationReason::ChildOrder))
        {
            ZOrderDirty_ = true;
        }
    }

private:
    PanelSlot& AddSlotImpl(std::unique_ptr<Widget> Child);
    Widget& AddChildImpl(std::unique_ptr<Widget> Child);
    std::size_t GetChildSlotIndex(std::size_t Index) const;
    void EnsureZOrder() const;   // Z 序索引缓存: 仅 ChildOrder 失效时重建(§4.4)

    std::vector<std::unique_ptr<PanelSlot>> Slots_;
    mutable std::vector<std::size_t> ZOrder_;
    mutable bool ZOrderDirty_{true};
};

} // namespace caelum::ui
