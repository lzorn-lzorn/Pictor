// UiApplication.hpp — UI 应用门面(补充方案 §0/§5).
//
// 组合 UiWindowManager / UiRouter / UiMediaRouter / UiWindowBus /
// UiShortcutManager / UiHandlerRegistry, 承担跨窗口职责:
//   * 全局指针事件: 按 Z 序三元组做窗口级命中 → 激活仲裁 → 局部坐标派发;
//   * 全局激活仲裁: activation_policy(Always/Auto/Never)+ 同帧冲突
//     顺序(模态 > 弹层 > Layer > zorder > 后请求); 帧末生效;
//   * 键盘: 活跃窗口派发 → 未消费按键进快捷键表 → Esc/关闭语义;
//   * 内置命令(window.* / route.* / media.* / focus.* / app.quit);
//   * 窗口事件 → 总线内置 topic 广播; 总线 send 按 key/group/tag 分发。
//
// 与《UI 系统设计方案》§6.1 UiApplication 对齐: 主线程禁锢, 引擎把平台
// 事件翻译为 Ui*Event 注入; 平台窗口创建/销毁由引擎按本类的窗口几何与
// 事件钩子执行。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UiHandlerRegistry.hpp>
#include <caelum/UiManifest.hpp>
#include <caelum/UiMediaRouter.hpp>
#include <caelum/UiRouter.hpp>
#include <caelum/UiShortcut.hpp>
#include <caelum/UiWindowBus.hpp>
#include <caelum/UiWindowManager.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace caelum::ui {

class PICTOR_CORE_API UiApplication
{
public:
    UiApplication();
    ~UiApplication();

    UiApplication(UiApplication const&) = delete;
    UiApplication& operator=(UiApplication const&) = delete;

    // ---- 子系统访问 ----
    [[nodiscard]] UiWindowManager& windows() noexcept { return Windows; }
    [[nodiscard]] UiRouter& router() noexcept { return Router; }
    [[nodiscard]] UiMediaRouter& media() noexcept { return Media; }
    [[nodiscard]] UiWindowBus& bus() noexcept { return Bus; }
    [[nodiscard]] UiShortcutManager& shortcuts() noexcept { return Shortcuts; }
    [[nodiscard]] UiHandlerRegistry& handlers() noexcept { return UiHandlerRegistry::instance(); }

    // ---- 清单与启动 ----
    std::expected<void, std::string> loadManifest(std::string_view Path);
    void startup();                                    // 打开 startup_windows

    // ---- 事件入口(全局坐标; 引擎翻译后调用) ----
    void processPointerEvent(UiPointerEvent Event);
    void processKeyEvent(UiKeyEvent Event);
    void processTextEvent(UiTextEvent Event);

    // ---- 帧推进: 激活仲裁 + 延迟销毁 ----
    void frame();

    // ---- 激活 ----
    // 请求激活(UserGesture = 用户点击等手势; 否则按策略约束).
    bool requestActivation(UiWindow& Window, bool UserGesture);
    void setActiveWindow(UiWindow* Window);            // 引擎直接指定(OS 焦点事件)
    [[nodiscard]] UiWindow* activeWindow() const noexcept { return ActiveWindow; }

    // ---- 窗口级命中(§3.2) ----
    [[nodiscard]] UiWindow* hitTestWindow(Point Position) const;

    // ---- 总线定向分发(§3.3) ----
    void sendBusTarget(UiBusTarget const& Target, UiBusMessage Message);

    // ---- 退出 ----
    void quit();
    Delegate<void()> OnQuit;

private:
    struct PendingActivation
    {
        UiWindow* Window{nullptr};
        bool UserGesture{false};
        int32_t Rank{0};
        uint64_t Sequence{0};
    };

    // 内置命令(快捷键 command 落点).
    bool runCommand(std::string_view Command, UiWindow* Target);
    // 快捷键命中回调.
    bool onShortcutInvoke(UiShortcutDesc const& Desc);
    // 窗口事件 → 总线内置 topic.
    void onWindowEvent(UiWindow& Window, EWindowEvent Event);
    // 新窗口创建: 接线 Dispatcher.OnUnhandledKey.
    void onWindowCreated(UiWindow& Window);
    // 活跃窗口未消费按键 → 快捷键表.
    void onUnhandledKey(UiKeyEvent const& Event);
    // 路由打开回调.
    UiWindow* onOpenRoute(UiRouteDesc const& Desc, UiParamMap const& Params);
    // 窗口拖动(空区按下 + schema.moveable).
    void beginWindowDrag(UiWindow& Window, Point LocalPoint);
    void endWindowDrag();
    void activatePending();
    void closeTransientIfNeeded(UiWindow* LostWindow);

    UiWindowManager Windows;
    UiRouter Router;
    UiMediaRouter Media;
    UiWindowBus Bus;
    UiShortcutManager Shortcuts;

    UiWindow* ActiveWindow{nullptr};
    std::vector<UiStartupWindowDesc> StartupWindows;
    std::vector<PendingActivation> PendingActivations;
    uint64_t ActivationSequence{0};
    uint64_t FrameCounter{0};

    UiWindow* DraggingWindow{nullptr};
    Point DragOffset{};
    bool DragMoved{false};
};

} // namespace caelum::ui
