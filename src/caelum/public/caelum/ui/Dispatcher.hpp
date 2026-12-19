// Dispatcher.hpp — 路由层(§5): 目标→冒泡 + 显式指针捕获(决策 D5).
//
// 职责: 命中/焦点/捕获/模态/悬停链 —— 树内路由, 不进总线(§5.1 分工铁律);
// 键盘 Tab 导航优先于控件派发; 未消费按键经 OnUnhandledKey 交给动作表(M6);
// 悬空引用防护: 结构变更置 TreeDirty(事件入口惰性校验)+ 销毁即时清缓存.

#pragma once

#include <caelum/ui/Events.hpp>
#include <caelum/ui/Widget.hpp>

#include <caelum/Core/Delegate.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace caelum::ui {

// 模态关闭策略(§5.5).
enum class EModalDismiss : std::uint8_t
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

    // 旧 onFocusLost → 新 onFocusGained(顺序即 §5.4 语义).
    void RequestFocus(Widget* W);
    void Clear();
    // Scope: 焦点链范围(模态栈顶或根); 返回是否成功移动.
    bool Advance(Widget* Scope, bool Backward);
    // 窗口焦点保留/恢复: false 时键盘不派发, 焦点对象保留.
    void NotifyWindowFocus(bool HasFocus) noexcept { WindowFocused_ = HasFocus; }
    [[nodiscard]] bool IsWindowFocused() const noexcept { return WindowFocused_; }
    // 悬空防护(§5.2): 断链焦点置空.
    void Validate(Widget const* Root) noexcept;

    [[nodiscard]] Widget* GetFocused() const noexcept { return Focused_; }

private:
    void RebuildChain(Widget* Scope);

    Widget* Focused_{nullptr};
    bool WindowFocused_{true};
    std::vector<Widget*> Chain_;   // 复用缓冲: 人速 O(n), 稳态零分配(§5.4)
};

// 模态路由栈(§5.5): 命中与键盘路由只看栈顶子树; 背景点击被屏障吞掉;
// push 保存焦点并聚焦栈顶首可聚焦, pop 恢复; 支持嵌套.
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
    void Pop();
    [[nodiscard]] Widget* Top() const noexcept;
    // 背景点击(命中栈顶子树之外): 吞掉并触发屏障回调(§5.5).
    void NotifyBarrierClick();
    // 悬空防护(§5.2).
    void Validate(Widget const* Root) noexcept;

    [[nodiscard]] std::vector<Entry> const& Entries() const noexcept { return Stack_; }

    // 焦点保存/恢复钩子(Dispatcher 接线).
    Delegate<void(Widget**)> OnFocusSave;     // push 时保存当前焦点
    Delegate<void(Widget*)> OnFocusRestore;   // pop 时恢复保存焦点
    Delegate<void(Widget*)> OnFocusFirst;     // push 后聚焦栈顶首可聚焦

private:
    std::vector<Entry> Stack_;
};

// 路由状态机(§5.2–5.8).
class Dispatcher
{
public:
    explicit Dispatcher(Widget& Root);

    // ---- 引擎注入入口(平台事件翻译后调用) ----
    void ProcessPointerEvent(UiPointerEvent Event);
    void ProcessKeyEvent(UiKeyEvent Event);
    void ProcessTextEvent(UiTextEvent Event);

    // ---- 显式指针捕获(§5.3 滑条/拖拽把手) ----
    void SetPointerCapture(Widget& W);
    void ReleasePointerCapture(Widget const& W);

    // ---- 观测接口(§14.2) ----
    [[nodiscard]] Widget* GetHoverTarget() const noexcept { return Hover_; }
    [[nodiscard]] Widget* GetCaptureTarget() const noexcept { return Primary_.Capture; }
    [[nodiscard]] Widget* GetPressedSource() const noexcept { return Primary_.Source; }
    [[nodiscard]] FocusManager& Focus() noexcept { return Focus_; }
    [[nodiscard]] FocusManager const& Focus() const noexcept { return Focus_; }
    [[nodiscard]] ModalStack& Modals() noexcept { return Modals_; }
    [[nodiscard]] ModalStack const& Modals() const noexcept { return Modals_; }

    // ---- 生命周期/防护(§5.2) ----
    void NotifyTreeStructureChanged() noexcept { TreeDirty_ = true; HitCacheValid_ = false; }
    void NotifyWidgetDetached(Widget const* W) noexcept;
    void NotifyWindowFocus(bool HasFocus);
    void ClearHover();

    // ---- 扩展点(冷路径) ----
    Delegate<void(ECursorShape)> OnCursorChanged;             // 光标形状变化时通知引擎(§6.3)
    Delegate<void(UiKeyEvent const&)> OnUnhandledKey;         // 未消费按键 → 动作表(§5.6)

private:
    struct PointerSession
    {
        Widget* Capture{nullptr};
        Widget* Source{nullptr};
        Point DownPos{};
        bool DragStarted{false};
        std::uint32_t Button{0};
        std::uint64_t Sequence{0};
    };

    // 焦点与模态栈的接线(ModalStack Delegate 成员指针订阅).
    void OnModalFocusSave(Widget** Out);
    void OnModalFocusRestore(Widget* W);
    void OnModalFocusFirst(Widget* Scope);

    void GuardCachedPointers();
    Widget* HitTest(Point P);
    void UpdateHover(Widget* NewTarget, Point P);
    void UpdateCursor(Widget* HoverTarget);
    EventReply DispatchPointer(Widget* Target, bool Bubble, UiPointerEvent& Event,
                               EventReply (Widget::*Fn)(UiPointerEvent const&, Point));
    EventReply DispatchKey(Widget* Target, UiKeyEvent const& Event);
    void ClearPress() noexcept { Primary_ = {}; }

    Widget& Root_;
    FocusManager Focus_;
    ModalStack Modals_;
    PointerSession Primary_;
    Widget* Hover_{nullptr};
    Point LastPointerPos_{};
    ECursorShape LastCursor_{ECursorShape::Arrow};
    bool TreeDirty_{false};
    // 命中缓存(§15.1 指针移动: 缓存目标重验, 失败才全树遍历).
    Widget* HitCache_{nullptr};
    Point HitCachePos_{};
    bool HitCacheValid_{false};
};

} // namespace caelum::ui
