// Widget.hpp — 控件树与对象模型(§2): 参考实现 Widget 内核的收编升级.
//
// 收编自参考实现: Slot 所有权模型 / 失效位传播 / 两遍布局 / 绘制栈 /
// 命中测试 / Leaf-Content-Panel 三形态.
// 本方案升级(v2 §3): 状态位由路由层唯一维护 / EVisibility 三态(Collapsed)
// / 测量缓存(约束+版本) / Z 序索引缓存 / UIId / 悬空防护钩子 /
// 结构变更通知(onTreeStructureChanged / onChildDetached).
// 评审修复: 延迟销毁(DetachedWidget/WidgetDeleter, P0-1)/ 局部重绘分段缓存
// (PaintSegment, P2-9)/ 通用子遍历(childAt → findById 与焦点链去 RTTI,
// P2-6/7)/ 局部坐标命中判定(containsLocalPoint, P2-4).

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Accessibility.hpp>
#include <caelum/DrawList.hpp>
#include <caelum/Events.hpp>
#include <caelum/layout/Layout.hpp>
#include <caelum/PaintContext.hpp>
#include <caelum/layout/Slot.hpp>
#include <caelum/UIEventBinding.hpp>

#include <caelum/StringId.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace caelum::ui{
class PaintContext;

// 延迟销毁队列(定义见 impl/DestroyQueue.hpp; 评审 P0-1).
struct WidgetDestroyQueue;

// 已脱离控件的自定义删除器: 派发期间析构 → 转入根队列延迟析构.
struct WidgetDeleter {
    std::shared_ptr<WidgetDestroyQueue> Queue;

    void operator()(Widget* W) const noexcept;
};

class PICTOR_CORE_API Widget : public IVisual {
public:
    ~Widget() override;

    Widget(Widget const &) = delete;

    Widget &operator=(Widget const &) = delete;

    // ---- 身份与树 ----
    StringId id() const noexcept {
        return Id;
    }

    void setId(StringId Value) noexcept {
        Id = Value;
    }

    // ---- DPI ----
    // 根携带窗口 DpiScale(§3.5); 控件经父链取有效值(未挂根 = 1).
    [[nodiscard]] virtual float dpiScale() const noexcept {
        return 1.0f;
    }

    [[nodiscard]] float effectiveDpiScale() const noexcept;

    Widget *parent() noexcept {
        return ParentSlot ? ParentSlot->parent() : nullptr;
    }

    Widget const *parent() const noexcept {
        return ParentSlot ? ParentSlot->parent() : nullptr;
    }

    Slot *slot() noexcept {
        return ParentSlot;
    }

    Slot const *slot() const noexcept {
        return ParentSlot;
    }

    // ---- 可见性与状态 ----
    void setVisibility(EVisibility Value) noexcept;

    EVisibility visibility() const noexcept {
        return Visibility;
    }

    bool isVisible() const noexcept {
        return Visibility == EVisibility::Visible;
    }

    // 状态位: 路由层/焦点管理器唯一维护(§2.1); 派生控件经 onStateChanged 响应.
    EWidgetState state() const noexcept {
        return State;
    }

    bool isHovered() const noexcept {
        return hasState(State, EWidgetState::Hovered);
    }

    bool isPressed() const noexcept {
        return hasState(State, EWidgetState::Pressed);
    }

    bool isFocused() const noexcept {
        return hasState(State, EWidgetState::Focused);
    }

    void setStateBits(EWidgetState Bits, bool Set);

    void setEnabled(bool Value) noexcept;

    bool isEnabled() const noexcept {
        return Enabled;
    }

    // 祖先链生效状态(禁用继承).
    bool isEffectivelyEnabled() const noexcept;

    // ---- 交互 ----
    // 为真时该控件自身可成为命中目标并接收事件; 为假时事件穿透给子控件.
    void setAcceptEvents(bool Value) noexcept;

    bool isAcceptEvents() const noexcept {
        return AcceptEvents;
    }

    void setFocusable(bool Value) noexcept;

    virtual bool isFocusable() const noexcept {
        return Focusable;
    }

    // ---- 设计期可拖动(运行时仅存储, 编辑器消费; json "moveable") ----
    void setMoveable(bool Value) noexcept {
        Moveable = Value;
    }

    bool isMoveable() const noexcept {
        return Moveable;
    }

    // ---- Tab 焦点遍历序(json "tab-order"): 0 = 按树序自动(默认) ----
    void setTabOrder(int32_t Value) noexcept {
        TabOrder = Value;
    }

    int32_t tabOrder() const noexcept {
        return TabOrder;
    }

    // ---- JSON 事件处理器(补充方案 §2.3; 经 UIHandlerRegistry 反射调用) ----
    // 绑定 "events" 对象声明的处理器 id; 路由层虚拟钩子未消费后调用.
    void setWidgetHandler(EWidgetEvent Event, StringId HandlerId) noexcept {
        WidgetHandlers[static_cast<size_t>(Event)] = HandlerId;
    }

    [[nodiscard]] StringId widgetHandler(EWidgetEvent Event) const noexcept {
        return WidgetHandlers[static_cast<size_t>(Event)];
    }

    // ---- 悬停提示(补充方案 §2.3; 主题侧绘制) ----
    void setTooltip(StringId Value) noexcept {
        TooltipText = Value;
    }

    [[nodiscard]] StringId tooltip() const noexcept {
        return TooltipText;
    }

    // ---- 光标覆盖(补充方案 §2.3; json "cursor" 字段) ----
    void setCursorShapeOverride(ECursorShape Shape) noexcept {
        CursorOverride = Shape;
    }

    [[nodiscard]] ECursorShape cursorShapeOverride() const noexcept {
        return CursorOverride.value_or(ECursorShape::Arrow);
    }

    // ---- 透明度 / 渲染变换(仅影响渲染与命中, §2.1) ----
    void setOpacity(float Value);

    float opacity() const noexcept {
        return Opacity;
    }

    // 为真时不被祖先区域裁剪(只被自身矩形裁剪), 可绘制到父区域之外.
    void setEnableOuterRender(bool Value) noexcept;

    bool isEnableOuterRender() const noexcept {
        return EnableOuterRender;
    }

    caelum::ui::RenderTransform const &renderTransform() const noexcept {
        return RenderTransform;
    }

    void setRenderTransform(caelum::ui::RenderTransform Value) noexcept;

    // @note 轴心归一化 (0..1), 角度弧度; 由 Slot 排列时同步锚点轴心/旋转.
    void setPivot(Vec2f Value) noexcept;

    Vec2f pivot() const noexcept {
        return RenderTransform.Pivot;
    }

    void setRotation(float Value);

    float rotation() const noexcept {
        return RenderTransform.Rotation;
    }

    // ---- 边界与布局参数 ----
    void setBounds(Rect Value);

    Rect bounds() const noexcept {
        return Bounds;
    }

    void setLayout(Layout const &Value);

    Layout const &layout() const noexcept;

    bool hasLayout() const noexcept;

    void clearLayout() noexcept;

    // @note 仅由 Slot 在挂接/脱离时维护(挂接前的锚点暂存于此).
    void setParentSlot(Slot* Parent) noexcept {
        ParentSlot = Parent;
    }

    std::optional<Layout> takePendingAnchor() noexcept;

    void setPendingAnchor(std::optional<Layout> Value) noexcept {
        PendingAnchor = std::move(Value);
    }

    void clearPendingAnchor() noexcept {
        PendingAnchor.reset();
    }

    // ---- 布局: 两遍模型 + 测量缓存 ----
    Vec2f measure(MeasureConstraints Constraints) const final;

    void arrange(Rect Bounds) final;

    // ---- 绘制: 产出数据, 不碰 GPU; 消费 paint 族失效(参考语义) ----
    void paint(PaintContext &Context) const;

    virtual size_t getChildCount() const noexcept {
        return 0;
    }

    // 通用子访问(评审 P2-6/7: 树遍历去 RTTI; 越界返回 nullptr).
    virtual Widget *getChildAt(size_t Index) noexcept {
        (void) Index;
        return nullptr;
    }

    // 通用挂接(加载器/工具用; 无 RTTI): 容器覆盖; 叶子拒绝(返回 false).
    virtual bool attachChild(std::unique_ptr<Widget> Child) {
        (void) Child;
        return false;
    }

    virtual Widget const *getChildAt(size_t Index) const noexcept {
        (void) Index;
        return nullptr;
    }

    // ---- 失效 ----
    void invalidate(EInvalidationReason Reason) noexcept;

    EInvalidationReason invalidationReason() const noexcept {
        return Invalidation;
    }

    bool isInvalidated(EInvalidationReason Reason = EInvalidationReason::All) const noexcept {
        return hasInvalidation(Invalidation, Reason);
    }

    // ---- 纹理失效(评审 P1-1 "全框架无纹理失效通路"): 设备丢失/渲染器重建
    // 后引擎对根调用, 递归强制各控件重传纹理(ImageWidget 覆盖销毁并重建;
    // TextWidget 覆盖强制重排; 字形图集另经 FontService::invalidateAtlases). ----
    void invalidateTextures();

    // ---- 命中测试 ----
    // Point 使用本控件的父坐标系(根控件即窗口逻辑坐标); 返回最深命中的可交互控件.
    Widget *hitTest(Point Position);

    Widget const *hitTest(Point Position) const;

    // 把窗口/父坐标系点换算为自身局部坐标(沿祖先链求逆, §4.3).
    Point localizePoint(Point Position) const noexcept;

    // 悬空防护(§5.2): parent 链走回根 = 仍挂树.
    bool isAttachedTo(Widget const* Root) const noexcept;

    // ---- 结构变更通知(悬空防护, §5.2) ----
    // 子控件销毁/脱离前由 Slot 通知; 沿父链到最顶后回调 onChildDetached.
    void notifyChildDetached(Widget const* Child) noexcept;

    // ---- 加载后结构校验(容器覆写; 错误计入加载错误列表, §1.6) ----
    virtual std::vector<std::string> validateStructure() {
        return {};
    }

    // ---- 帧推进(动画控件; UIRoot::tick 驱动, §1.7) ----
    // wantsTick() 为 true 时根收集本控件并在每帧调用 onTick(Dt).
    [[nodiscard]] virtual bool wantsTick() const noexcept {
        return false;
    }

    virtual void onTick(float DeltaSeconds) {
        (void)DeltaSeconds;
    }

    // ---- 按 id 深度优先查找(热重载/序列化用, 冷路径; 通用遍历, 评审 P2-7) ----
    Widget *findById(StringId WidgetId) noexcept;

    Widget const *findById(StringId WidgetId) const noexcept;

    // ---- 输入钩子(目标阶段; EventReply::Handled 停止冒泡, §5.2) ----
    virtual EventReply onPointerDown(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerUp(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerClicked(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerMoved(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerEnter(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerLeave(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onPointerWheel(UIPointerEvent const &Event, Point LocalPoint);

    virtual EventReply onkeydown(UIKeyEvent const &Event);

    virtual EventReply onkeyup(UIKeyEvent const &Event);

    virtual void onDragStarted(UIDragEvent const &) {
    }

    // ---- 焦点 / 文本 / 无障碍 / 手柄 ----
    virtual void onFocusGained() {
    }

    virtual void onFocusLost() {
    }

    virtual ITextInputHandler *asTextInputHandler() noexcept {
        return nullptr;
    }

    virtual void describe(AccessibilityNode &) const {
    }

    [[nodiscard]] virtual ECursorShape cursorShape() const noexcept {
        return CursorOverride.value_or(ECursorShape::Arrow);
    }

    [[nodiscard]] virtual bool paintsFocusRing() const noexcept {
        return false;
    }

    // 半开区间命中判定(父坐标系下的自身矩形; 面板子遍历的门槛, §5.2).
    bool containsPoint(Point Position) const noexcept;

    // ---- 延迟销毁队列(评审 P0-1) ----
    [[nodiscard]] std::shared_ptr<WidgetDestroyQueue> destroyQueue() const noexcept {
        return DestroyQueue;
    }

    void setDestroyQueue(std::shared_ptr<WidgetDestroyQueue> Queue) noexcept {
        DestroyQueue = std::move(Queue);
    }

protected:
    Widget() = default;

    friend class Dispatcher; // 路由层需要命中包含判定与局部判定(§5.2)
    friend class Slot;       // 挂接时下发销毁队列/根指针

    virtual Vec2f onMeasure(MeasureConstraints Constraints) const;

    virtual void onArrange(Rect LocalContent);

    virtual void onPaint(PaintContext &Context) const;

    // 纹理失效钩子(评审 P1-1): invalidateTextures 遍历时回调; 默认空实现.
    virtual void onInvalidateTextures() {
    }

    virtual void paintChildren(PaintContext &) const {
    }

    virtual void arrangeChildren(Rect) {
    }

    // 命中测试的孩子遍历(后添加的优先); Point 使用父坐标系.
    virtual Widget const *hitTestChildren(Point) const {
        return nullptr;
    }

    // 是否裁剪到自身边界(TextWidget 出界渲染时返回 false, §16).
    [[nodiscard]] virtual bool shouldClipSelf() const noexcept {
        return true;
    }

    // 状态位变化钩子(§9.3 状态过渡与样式伪类的统一驱动点).
    virtual void onStateChanged(EWidgetState OldState, EWidgetState NewState);

    // 失效到达本节点时的钩子(派生类持久化缓存失效信号; 失效位会被帧循环消费).
    virtual void oninvalidated(EInvalidationReason Reason) {
        (void) Reason;
    }

    // 结构变更到达最顶控件(根)时的钩子: UIRoot 覆盖后转发路由层置 TreeDirty.
    virtual void onTreeStructureChanged() {
    }

    // 子控件销毁/脱离到达最顶控件(根)时的钩子: UIRoot 覆盖后转发路由层即刻清缓存.
    virtual void onChildDetached(Widget const* Child) {
        (void) Child;
    }

    // 局部坐标命中判定(自身矩形 [0,W)x[0,H); 评审 P2-4: 命中缓存与命中测试共用).
    [[nodiscard]] bool containsLocalPoint(Point Local) const noexcept {
        return Local.x() >= 0 && Local.y() >= 0 &&
               Local.x() < Bounds.W && Local.y() < Bounds.H;
    }

private:
    struct MeasureCacheEntry {
        bool               Valid{false};
        uint32_t           Version{0};
        MeasureConstraints Key{};
        Vec2f              Desired{};
    };

    void consumeInvalidation(EInvalidationReason Reason) const noexcept;

protected:
    // 结构变更通知(§5.2): 走链到最顶后回调 onTreeStructureChanged.
    void notifyTreeStructureChanged() noexcept;

private:
    Rect                                   Bounds{};
    Slot*                                  ParentSlot{};
    std::optional<Layout>                  PendingAnchor;
    EVisibility                            Visibility{EVisibility::Visible};
    EWidgetState                           State{EWidgetState::None};
    bool                                   Enabled{true};
    bool                                   AcceptEvents{false};
    bool                                   Focusable{false};
    bool                                   Moveable{false};
    bool                                   EnableOuterRender{false};
    int32_t                                TabOrder{0};
    float                                  Opacity{1.0f};
    RenderTransform                        RenderTransform{};
    StringId                               Id{};
    StringId                               TooltipText{};
    std::array<StringId, WidgetEventCount> WidgetHandlers{};
    std::optional<ECursorShape>            CursorOverride{};
    uint32_t                               measureVersion{0}; // 布局相关失效 +1 → 测量缓存作废(§3.1)
    mutable EInvalidationReason            Invalidation{EInvalidationReason::All};
    mutable MeasureCacheEntry              measureCache{};
    std::shared_ptr<WidgetDestroyQueue>    DestroyQueue; // 挂接时从根继承(评审 P0-1)
    mutable PaintSegment                   PaintCache;   // 局部重绘分段缓存(评审 P2-9)
};

// ---- 三形态(§2.1) ----
class LeafWidget : public Widget {
public:
    size_t getChildCount() const noexcept final {
        return 0;
    }

protected:
    void paintChildren(PaintContext &Context) const final {
        (void) Context;
    }

    void arrangeChildren(Rect LocalContent) final {
        (void) LocalContent;
    }

    Widget const *hitTestChildren(Point Position) const final {
        (void) Position;
        return nullptr;
    }
};

class ContentWidget : public Widget {
public:
    size_t getChildCount() const noexcept final {
        return ChildSlot ? 1 : 0;
    }

    Widget *child() noexcept {
        return ChildSlot ? ChildSlot->child() : nullptr;
    }

    Widget const *child() const noexcept {
        return ChildSlot ? ChildSlot->child() : nullptr;
    }

    LeafSlot *childSlot() noexcept {
        return ChildSlot.get();
    }

    LeafSlot const *childSlot() const noexcept {
        return ChildSlot.get();
    }

    Widget *getChildAt(size_t Index) noexcept final {
        return Index == 0 ? child() : nullptr;
    }

    Widget const *getChildAt(size_t Index) const noexcept final {
        return Index == 0 ? child() : nullptr;
    }

    // 启用 Fill 填充分配(参考语义).
    LeafSlot &addSlot(std::unique_ptr<Widget> Child) {
        return addSlotImpl(std::move(Child));
    }

    template<class D>
    LeafSlot &addSlot(std::unique_ptr<Widget, D> Child) {
        return addSlotImpl(std::unique_ptr<Widget>(Child.release()));
    }

    void setChild(std::unique_ptr<Widget> Child) {
        setChildImpl(std::move(Child));
    }

    template<class D>
    void setChild(std::unique_ptr<Widget, D> Child) {
        setChildImpl(std::unique_ptr<Widget>(Child.release()));
    }

    DetachedWidget takeChild() noexcept;

    bool attachChild(std::unique_ptr<Widget> Child) override {
        if (!Child)
            return false;
        setChild(std::move(Child));
        return true;
    }

protected:
    Vec2f onMeasure(MeasureConstraints Constraints) const override;

    void paintChildren(PaintContext &Context) const final;

    void arrangeChildren(Rect LocalContent) final;

    Widget const *hitTestChildren(Point Position) const final;

private:
    LeafSlot &addSlotImpl(std::unique_ptr<Widget> Child);

    void setChildImpl(std::unique_ptr<Widget> Child);

    std::unique_ptr<LeafSlot> ChildSlot;
};

class PanelWidget : public Widget {
public:
    using Widget::slot;

    size_t getChildCount() const noexcept final;

    size_t slotCount() const noexcept {
        return Slots.size();
    }

    PanelSlot &addSlot(std::unique_ptr<Widget> Child) {
        return addSlotImpl(std::move(Child));
    }

    template<class D>
    PanelSlot &addSlot(std::unique_ptr<Widget, D> Child) {
        return addSlotImpl(std::unique_ptr<Widget>(Child.release()));
    }

    Widget &addChild(std::unique_ptr<Widget> Child) {
        return addChildImpl(std::move(Child));
    }

    bool attachChild(std::unique_ptr<Widget> Child) override {
        if (!Child)
            return false;
        addChild(std::move(Child));
        return true;
    }

    template<class D>
    Widget &addChild(std::unique_ptr<Widget, D> Child) {
        return addChildImpl(std::unique_ptr<Widget>(Child.release()));
    }

    Widget &child(size_t Index);

    Widget const &child(size_t Index) const;

    PanelSlot &childSlot(size_t Index);

    PanelSlot const &childSlot(size_t Index) const;

    // 按包含空插槽的索引访问插槽; 子控件索引则跳过空插槽(参考语义).
    PanelSlot &slot(size_t Index);

    PanelSlot const &slot(size_t Index) const;

    PanelSlot *slotForChild(Widget const &Child) noexcept;

    PanelSlot const *slotForChild(Widget const &Child) const noexcept;

    Widget *getChildAt(size_t Index) noexcept final;

    Widget const *getChildAt(size_t Index) const noexcept final;

    DetachedWidget takeChild(size_t Index);

    void removeSlot(size_t Index);

    // 清空全部子控件(根析构前调用, 保证回调时路由层仍存活).
    void clearChildren();

protected:
    // 子插槽工厂; CanvasPanel 覆盖为 CanvasSlot, FlexibleBox 覆盖为 FlexibleSlot.
    virtual std::unique_ptr<PanelSlot> createSlot(std::unique_ptr<Widget> Child);

    Vec2f onMeasure(MeasureConstraints Constraints) const override;

    void paintChildren(PaintContext &Context) const final;

    void arrangeChildren(Rect LocalContent) override;

    Widget const *hitTestChildren(Point Position) const final;

    // 子顺序/Z 序失效到达本节点 → Z 序索引缓存重建(§4.4; 失效位会被帧消费,
    // 因此缓存脏标记必须持久化).
    void oninvalidated(EInvalidationReason Reason) override {
        if (hasInvalidation(Reason, EInvalidationReason::ChildOrder)) {
            ZOrderDirty = true;
        }
    }

private:
    PanelSlot &addSlotImpl(std::unique_ptr<Widget> Child);

    Widget &addChildImpl(std::unique_ptr<Widget> Child);

    size_t childSlotIndex(size_t Index) const;

    void ensureZOrder() const; // Z 序索引缓存: 仅 ChildOrder 失效时重建(§4.4)

    std::vector<std::unique_ptr<PanelSlot> > Slots;
    mutable std::vector<size_t>              ZOrder;
    mutable bool                             ZOrderDirty{true};
};
} // namespace caelum::ui
