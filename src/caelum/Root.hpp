// Root.hpp — UiRoot: 每窗口一棵树的门面(§6.1 引擎无关版).
//
// 引擎接入方式:
//   * 创建 UiRoot → 每帧 setLogicalSize(窗口逻辑尺寸);
//   * 平台事件翻译为 Ui*Event 后调用 process*Event(§6.1/附录 D);
//   * frame() 消费失效并重建绘制列表; 返回 true 表示列表变化(引擎据此
//     submitDrawList(list, false), 否则可复用上一帧缓冲 submitDrawList(list, true));
//   * 渲染器实现 IUIRenderer 后经 PaintContext 传递给控件绘制期上传纹理.

#pragma once

#include <caelum/Dispatcher.hpp>
#include <caelum/DrawList.hpp>
#include <caelum/CanvasPanel.hpp>

namespace caelum::ui {

class UiRoot : public CanvasPanel   // CanvasPanel 定义于 widgets/CanvasPanel.hpp
{
public:
    UiRoot();
    ~UiRoot() override;

    // 窗口逻辑尺寸(根边界); 物理像素换算由渲染层按 dpiScale 完成(§3.5).
    void SetLogicalSize(Size Size);
    [[nodiscard]] Size GetLogicalSize() const noexcept;
    void SetDpiScale(float Scale) noexcept;
    [[nodiscard]] float GetDpiScale() const noexcept { return DpiScale_; }

    // ---- 渲染器(评审 P3: 绘制期可上传纹理) ----
    void SetRenderer(IUIRenderer* Renderer) noexcept { Renderer_ = Renderer; }
    [[nodiscard]] IUIRenderer* GetRenderer() const noexcept { return Renderer_; }

    // ---- 引擎注入入口(平台事件翻译后调用, §6.1) ----
    void ProcessPointerEvent(UiPointerEvent Event);
    void ProcessKeyEvent(UiKeyEvent Event);
    void ProcessTextEvent(UiTextEvent Event);
    void NotifyWindowFocus(bool HasFocus) { Dispatcher_.NotifyWindowFocus(HasFocus); }

    // 动画/悬停计时推进(§9.4 预留).
    void Tick(float Dt) { (void)Dt; }

    // 失效消费 + 重建绘制列表(§4.4/§6.1 frame).
    // @return true = 列表重建(需重新提交); false = 稳态零重建(复用上一帧).
    bool Frame();

    // 清空延迟销毁队列(评审 P0-1; 事件末尾/帧内/析构前调用).
    void FlushPendingDestroy();

    // 当前是否处于事件派发中(评审 P0-1, 测试/诊断用).
    [[nodiscard]] bool IsDispatching() const noexcept;

    [[nodiscard]] UIDrawList const& GetDrawList() const noexcept { return DrawList_; }
    [[nodiscard]] Dispatcher& GetDispatcher() noexcept { return Dispatcher_; }
    [[nodiscard]] Dispatcher const& GetDispatcher() const noexcept { return Dispatcher_; }
    [[nodiscard]] FocusManager& GetFocus() noexcept { return Dispatcher_.Focus(); }
    [[nodiscard]] ModalStack& GetModals() noexcept { return Dispatcher_.Modals(); }
    [[nodiscard]] std::uint64_t GetFrameId() const noexcept { return FrameId_; }

protected:
    // 结构变更到达根(§5.2): 转发路由层置 TreeDirty.
    void OnTreeStructureChanged() override { Dispatcher_.NotifyTreeStructureChanged(); }
    // 子控件销毁/脱离到达根(§5.2): 路由层即刻清缓存.
    void OnChildDetached(Widget const* Child) override { Dispatcher_.NotifyWidgetDetached(Child); }

private:
    // 声明顺序即析构顺序的逆序: Dispatcher 最先声明 → 最后析构,
    // 保证 UiRoot 析构清空子树(基类成员后析构)时路由层仍存活(§5.2).
    Dispatcher Dispatcher_;
    UIDrawList DrawList_;
    IUIRenderer* Renderer_{nullptr};
    float DpiScale_{1.0f};
    std::uint64_t FrameId_{0};
};

} // namespace caelum::ui
