// Dispatcher.hpp — 路由层(§5): 目标→冒泡 + 显式指针捕获(决策 D5).
//
// 职责: 命中/焦点/捕获/模态/悬停链 —— 树内路由, 不进总线(§5.1 分工铁律);
// 键盘 Tab 导航优先于控件派发, 但焦点链上的文本处理器可声明吃掉 Tab
// (评审 P1-3 修复: wantsKeyForText 先于导航); 未消费按键经 OnUnhandledKey
// 交给动作表(M6); 悬空引用防护: 结构变更置 TreeDirty(事件入口惰性校验)+
// 销毁即时清缓存; 派发期间经根销毁队列延迟析构(评审 P0-1).

#pragma once

#include <caelum/Events.hpp>
#include <caelum/widgets/Widget.hpp>

#include <caelum/Delegate.hpp>

#include <array>
#include <cstdint>
#include <thread>
#include <vector>

namespace caelum::ui {

// 模态关闭策略(§5.5).
enum class EModalDismiss : uint8_t
{
    None,           // 不响应背景点击
    OnBarrierClick, // 背景点击触发屏障回调
};

class Dispatcher;

// 焦点管理器(§5.4): 焦点链 preorder 收集; Tab/Shift+Tab 前进/后退/回绕;
// 窗口失焦保留焦点对象(键盘不派发); 模态期间焦点陷阱在栈顶.
class FocusManager
{
public:
    FocusManager() = default;

    // 旧 onFocusLost → 新 onFocusGained(顺序即 §5.4 语义; 状态位在回调前
    // 已反映新状态, 评审 P3).
    void requestFocus(Widget* W);
    void clear();
    // Scope: 焦点链范围(模态栈顶或根); 返回是否成功移动.
    bool advance(Widget* Scope, bool Backward);
    // 窗口焦点保留/恢复: false 时键盘不派发, 焦点对象保留.
    void notifyWindowFocus(bool HasFocus) noexcept { WindowFocused = HasFocus; }
    [[nodiscard]] bool isWindowFocused() const noexcept { return WindowFocused; }
    // 悬空防护(§5.2): 断链焦点置空.
    void validate(Widget const* Root) noexcept;

    [[nodiscard]] Widget* focused() const noexcept { return Focused; }

private:
    void rebuildChain(Widget* Scope);

    Widget* Focused{nullptr};
    bool WindowFocused{true};
    std::vector<Widget*> Chain;   // 复用缓冲: 人速 O(n), 稳态零分配(§5.4)
};

// 模态路由栈(§5.5): 命中与键盘路由只看栈顶子树; 背景点击被屏障吞掉;
// push 保存焦点并聚焦栈顶首可聚焦, pop 恢复; 支持嵌套.
// 评审 P1-2 修复: 屏障回调在调用前移出栈(回调内 Pop 安全).
class ModalStack
{
public:
    struct Entry
    {
        Widget* Root{nullptr};
        EModalDismiss Dismiss{EModalDismiss::None};
        Widget* SavedFocus{nullptr};
        Delegate<void()> BarrierClick;
    };

    void Push(Widget* Root, EModalDismiss Dismiss = EModalDismiss::None,
              Delegate<void()> BarrierClick = {});
    // 工效重载(评审 P3): 直接接受可调用对象.
    template<class Callable>
    void Push(Widget* Root, EModalDismiss Dismiss, Callable&& BarrierClick)
    {
        Delegate<void()> Callback;
        Callback.subscribe(std::forward<Callable>(BarrierClick));
        Push(Root, Dismiss, std::move(Callback));
    }
    void Pop();
    [[nodiscard]] Widget* top() const noexcept;
    // 背景点击(命中栈顶子树之外): 吞掉并触发屏障回调(§5.5).
    void notifyBarrierClick();
    // 悬空防护(§5.2).
    void validate(Widget const* Root) noexcept;

    [[nodiscard]] std::vector<Entry> const& entries() const noexcept { return Stack; }

    // 焦点保存/恢复钩子(Dispatcher 接线).
    Delegate<void(Widget**)> OnFocusSave;     // push 时保存当前焦点
    Delegate<void(Widget*)> OnFocusRestore;   // pop 时恢复保存焦点
    Delegate<void(Widget*)> OnFocusFirst;     // push 后聚焦栈顶首可聚焦

private:
    std::vector<Entry> Stack;
};

// 路由状态机(§5.2–5.8).
class Dispatcher
{
public:
    explicit Dispatcher(Widget& Root);

    // ---- 引擎注入入口(平台事件翻译后调用) ----
    void processPointerEvent(UIPointerEvent Event);
    void ProcessKeyEvent(UIKeyEvent Event);
    void ProcessTextEvent(UITextEvent Event);

    // ---- 显式指针捕获(§5.3 滑条/拖拽把手) ----
    void setPointerCapture(Widget& W);
    void releasePointerCapture(Widget const& W);

    // ---- 观测接口(§14.2) ----
    [[nodiscard]] Widget* hoverTarget() const noexcept { return Hover; }
    [[nodiscard]] Widget* captureTarget() const noexcept { return Primary.Capture; }
    [[nodiscard]] Widget* pressedSource() const noexcept { return Primary.Source; }
    [[nodiscard]] FocusManager& focus() noexcept { return Focus; }
    [[nodiscard]] FocusManager const& focus() const noexcept { return Focus; }
    [[nodiscard]] ModalStack& modals() noexcept { return Modals; }
    [[nodiscard]] ModalStack const& modals() const noexcept { return Modals; }
    // 全树命中测试次数(评审 P2-4 缓存命中率的诊断/测试用).
    [[nodiscard]] uint64_t fullHitTestCount() const noexcept { return FullhitTestCount; }

    // ---- 生命周期/防护(§5.2) ----
    void notifyTreeStructureChanged() noexcept { TreeDirty = true; HitCacheisValid = false; }
    void notifyWidgetDetached(Widget const* W) noexcept;
    void notifyWindowFocus(bool HasFocus);
    void clearHover();

    // ---- 扩展点(冷路径) ----
    Delegate<void(ECursorShape)> OnCursorChanged;             // 光标形状变化时通知引擎(§6.3)
    Delegate<void(UIKeyEvent const&)> OnUnhandledKey;         // 未消费按键 → 动作表(§5.6)

private:
    struct PointerSession
    {
        Widget* Capture{nullptr};
        Widget* Source{nullptr};
        Point DownPos{};
        bool DragStarted{false};
        uint32_t Button{0};
        uint64_t Sequence{0};
    };

    // 焦点与模态栈的接线(ModalStack Delegate 成员指针订阅).
    void onModalFocusSave(Widget** Out);
    void onModalFocusRestore(Widget* W);
    void onModalFocusFirst(Widget* Scope);

    void guardCachedPointers();
    Widget* hitTest(Point P);
    void updateHover(Widget* NewTarget, UIPointerEvent const& SourceEvent);
    void updateCursor(Widget* HoverTarget);
    EventReply dispatchPointer(Widget* Target, bool Bubble, UIPointerEvent& Event,
                               EventReply (Widget::*Fn)(UIPointerEvent const&, Point));
    EventReply dispatchKey(Widget* Target, UIKeyEvent const& Event);
    void clearPress() noexcept { Primary = {}; }
    // 线程禁锢断言(评审 P3, §15.3).
    void assertOwnerThread() const noexcept;

    Widget& Root;
    FocusManager Focus;
    ModalStack Modals;
    PointerSession Primary;
    Widget* Hover{nullptr};
    Point LastPointerPos{};
    uint64_t LastSequence{0};
    uint64_t LastFrameId{0};
    ECursorShape LastCursor{ECursorShape::Arrow};
    bool TreeDirty{false};
    // 命中缓存(§15.1 指针移动: 缓存目标重验, 失败才全树遍历; 评审 P2-4).
    // 评审 P1-8: 缓存命中判定每次重算 localizePoint(祖先布局移动即失效,
    // 正确性优先), 故指针位置缓存 HitCachePos 删除(存而不用).
    Widget* HitCache{nullptr};
    bool HitCacheisValid{false};
    uint64_t FullhitTestCount{0};
    std::thread::id OwnerThread{std::this_thread::get_id()};
};

} // namespace caelum::ui
