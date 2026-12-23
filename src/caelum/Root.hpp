// Root.hpp — UIRoot: 每窗口一棵树的门面(§6.1 引擎无关版).
//
// 引擎接入方式:
//   * 创建 UIRoot → 每帧 setLogicalSize(窗口逻辑尺寸);
//   * 平台事件翻译为 UI*Event 后调用 process*Event(§6.1/附录 D);
//   * frame() 消费失效并重建绘制列表; 返回 true 表示列表变化(引擎据此
//     submitDrawList(list, false), 否则可复用上一帧缓冲 submitDrawList(list, true));
//   * 渲染器实现 IUIRenderer 后经 PaintContext 传递给控件绘制期上传纹理.

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Dispatcher.hpp>
#include <caelum/DrawList.hpp>
#include <caelum/widgets/CanvasPanel.hpp>

#include <memory>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API UIRoot : public CanvasPanel   // CanvasPanel 定义于 widgets/CanvasPanel.hpp
{
public:
    UIRoot();
    ~UIRoot() override;

    // 窗口逻辑尺寸(根边界); 物理像素换算由渲染层按 dpiScale 完成(§3.5).
    void setLogicalSize(Size LogicalSize);
    [[nodiscard]] Size logicalsize() const noexcept;
    void setDpiScale(float Scale) noexcept;
    [[nodiscard]] float dpiScale() const noexcept override { return DpiScale; }

    // ---- 渲染器(评审 P3: 绘制期可上传纹理) ----
    void setRenderer(IUIRenderer* Renderer) noexcept { this->Renderer = Renderer; }
    [[nodiscard]] IUIRenderer* renderer() const noexcept { return Renderer; }

    // ---- 引擎注入入口(平台事件翻译后调用, §6.1) ----
    void processPointerEvent(UIPointerEvent Event);
    void ProcessKeyEvent(UIKeyEvent Event);
    void ProcessTextEvent(UITextEvent Event);
    void notifyWindowFocus(bool HasFocus) { Dispatcher.notifyWindowFocus(HasFocus); }

    // 动画/悬停计时推进(§9.4; 遍历注册的动画控件, 稳态零分配).
    void tick(float Dt);

    // 失效消费 + 重建绘制列表(§4.4/§6.1 frame).
    // @return true = 列表重建(需重新提交); false = 稳态零重建(复用上一帧).
    bool frame();

    // 清空延迟销毁队列(评审 P0-1; 事件末尾/帧内/析构前调用).
    void flushPendingDestroy();

    // 当前是否处于事件派发中(评审 P0-1, 测试/诊断用).
    [[nodiscard]] bool isDispatching() const noexcept;

    [[nodiscard]] UIDrawList const& drawList() const noexcept { return DrawList; }
    [[nodiscard]] Dispatcher& dispatcher() noexcept { return Dispatcher; }
    [[nodiscard]] Dispatcher const& dispatcher() const noexcept { return Dispatcher; }
    [[nodiscard]] FocusManager& focus() noexcept { return Dispatcher.focus(); }
    [[nodiscard]] ModalStack& modals() noexcept { return Dispatcher.modals(); }
    [[nodiscard]] uint64_t frameId() const noexcept { return FrameId; }

protected:
    // 结构变更到达根(§5.2): 转发路由层置 TreeDirty + 重建动画控件列表.
    void onTreeStructureChanged() override {
        Dispatcher.notifyTreeStructureChanged();
        TickablesDirty = true;
    }
    // 子控件销毁/脱离到达根(§5.2): 路由层即刻清缓存.
    void onChildDetached(Widget const* Child) override {
        Dispatcher.notifyWidgetDetached(Child);
        TickablesDirty = true;
    }

private:
    // 重建动画控件列表(wantsTick() 为真的子树节点; 人速操作).
    void rebuildTickables() noexcept;
    void collectTickables(Widget& Node, std::vector<Widget*>& Out);

    // 声明顺序即析构顺序的逆序: Dispatcher 最先声明 → 最后析构,
    // 保证 UIRoot 析构清空子树(基类成员后析构)时路由层仍存活(§5.2).
    Dispatcher Dispatcher;
    UIDrawList DrawList;
    // 延迟销毁换出缓冲(§15.1 零分配): 跨事件复用以避免每次 flush 构造
    // vector —— MSVC Debug STL 的 vector 构造即分配 16B 迭代器代理,
    // 每指针事件一分配会打破"稳态零分配"硬指标.
    std::vector<std::unique_ptr<Widget>> DestroyBatch;
    std::vector<Widget*> Tickables;    // 动画控件(wantsTick; 结构变更后重建)
    bool TickablesDirty{true};
    IUIRenderer* Renderer{nullptr};
    float DpiScale{1.0f};
    uint64_t FrameId{0};
};

} // namespace caelum::ui
