// UIApplication.hpp — UI 应用门面(补充方案 §0/§5).
//
// 组合 UIWindowManager / UIRouter / UIMediaRouter / UIWindowBus /
// UIShortcutManager / UIHandlerRegistry, 承担跨窗口职责:
//   * 全局指针事件: 按 Z 序三元组做窗口级命中 → 激活仲裁 → 局部坐标派发;
//   * 全局激活仲裁: activation_policy(Always/Auto/Never)+ 同帧冲突
//     顺序(模态 > 弹层 > Layer > zorder > 后请求); 帧末生效;
//   * 键盘: 活跃窗口派发 → 未消费按键进快捷键表 → Esc/关闭语义;
//   * 内置命令(window.* / route.* / media.* / focus.* / app.quit);
//   * 窗口事件 → 总线内置 topic 广播; 总线 send 按 key/group/tag 分发。
//
// 与《UI 系统设计方案》§6.1 UIApplication 对齐: 主线程禁锢, 引擎把平台
// 事件翻译为 UI*Event 注入; 平台窗口创建/销毁由引擎按本类的窗口几何与
// 事件钩子执行。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UIHandlerRegistry.hpp>
#include <caelum/UIManifest.hpp>
#include <caelum/UIMediaRouter.hpp>
#include <caelum/UIRouter.hpp>
#include <caelum/UIShortcut.hpp>
#include <caelum/UIWindowBus.hpp>
#include <caelum/UIWindowManager.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API UIApplication
{
public:
    UIApplication();
    ~UIApplication();

    UIApplication(UIApplication const&) = delete;
    UIApplication& operator=(UIApplication const&) = delete;

    // ---- 子系统访问 ----
    [[nodiscard]] UIWindowManager& windows() noexcept { return Windows; }
    [[nodiscard]] UIRouter& router() noexcept { return Router; }
    [[nodiscard]] UIMediaRouter& media() noexcept { return Media; }
    [[nodiscard]] UIWindowBus& bus() noexcept { return Bus; }
    [[nodiscard]] UIShortcutManager& shortcuts() noexcept { return Shortcuts; }
    [[nodiscard]] UIHandlerRegistry& handlers() noexcept { return UIHandlerRegistry::instance(); }

    // ---- 清单与启动 ----
    std::expected<void, std::string> loadManifest(std::string_view Path);
    void startup();                                    // 打开 startup_windows

    // ---- 事件入口(全局坐标; 引擎翻译后调用) ----
    void processPointerEvent(UIPointerEvent Event);
    void processKeyEvent(UIKeyEvent Event);
    void processTextEvent(UITextEvent Event);

    // ---- 帧推进: 激活仲裁 + 延迟销毁 ----
    void frame();

    // ---- 激活 ----
    // 请求激活(UserGesture = 用户点击等手势; 否则按策略约束).
    bool requestActivation(UIWindow& Window, bool UserGesture);
    void setActiveWindow(UIWindow* Window);            // 引擎直接指定(OS 焦点事件)
    [[nodiscard]] UIWindow* activeWindow() const noexcept { return ActiveWindow; }

    // ---- 窗口级命中(§3.2) ----
    [[nodiscard]] UIWindow* hitTestWindow(Point Position) const;

    // ---- 总线定向分发(§3.3) ----
    void sendBusTarget(UIBusTarget const& Target, UIBusMessage Message);

    // ---- 退出 ----
    void quit();
    Delegate<void()> OnQuit;

private:
    struct PendingActivation
    {
        UIWindow* Window{nullptr};
        bool UserGesture{false};
        int32_t Rank{0};
        uint64_t Sequence{0};
    };

    // 内置命令(快捷键 command 落点).
    bool runCommand(std::string_view Command, UIWindow* Target);
    // 快捷键命中回调.
    bool onShortcutInvoke(UIShortcutDesc const& Desc);
    // 窗口事件 → 总线内置 topic.
    void onWindowEvent(UIWindow& Window, EWindowEvent Event);
    // 新窗口创建: 接线 Dispatcher.OnUnhandledKey.
    void onWindowCreated(UIWindow& Window);
    // 活跃窗口未消费按键 → 快捷键表.
    void onUnhandledKey(UIKeyEvent const& Event);
    // 路由打开回调.
    UIWindow* onOpenRoute(UIRouteDesc const& Desc, UIParamMap const& Params);
    // 窗口拖动(空区按下 + schema.moveable).
    void beginWindowDrag(UIWindow& Window, Point LocalPoint);
    void endWindowDrag();
    void activatePending();
    void closeTransientIfNeeded(UIWindow* LostWindow);

    UIWindowManager Windows;
    UIRouter Router;
    UIMediaRouter Media;
    UIWindowBus Bus;
    UIShortcutManager Shortcuts;

    UIWindow* ActiveWindow{nullptr};
    std::vector<UIStartupWindowDesc> StartupWindows;
    std::vector<PendingActivation> PendingActivations;
    uint64_t ActivationSequence{0};
    uint64_t FrameCounter{0};

    UIWindow* DraggingWindow{nullptr};
    Point DragOffset{};
    bool DragMoved{false};
};

} // namespace caelum::ui
