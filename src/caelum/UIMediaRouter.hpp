// UIMediaRouter.hpp — 媒体路由(补充方案 §3.4).
//
// 音频总线树(清单 buses): 音量级联, 仲裁域 = 总线, 跨总线互不压制。
// 仲裁策略: Concurrent 不参与也不受压; Auto 有 DuckOthers/Exclusive
// 活跃源时被 duck; DuckOthers 压制本总线非 Concurrent 源; Exclusive
// 同总线同时至多一个, priority 大者胜(相等后请求者胜), 败者触发
// on_audio_focus_loss(返回 false 阻止默认暂停)。
//
// 全屏组(fullscreen_group): 同组同时至多一个全屏, 新请求强制旧者退出。
// 媒体键目标: 活跃窗口 → 最近音频焦点窗口 → 最近媒体窗口(scope 约束)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UIWindow.hpp>

#include <string>
#include <string_view>
#include <unordered_map>

namespace caelum::ui {

struct UIAudioBusDesc
{
    std::string Id;                 // "id"
    std::string Parent;             // "parent": 空 = 根
    float Volume{1.0f};             // "volume"
};

class PICTOR_CORE_API UIMediaRouter
{
public:
    UIMediaRouter() = default;

    // ---- 总线 ----
    // 注册/更新总线; id 空 / parent 成环 → 拒绝并输出错误.
    bool addBus(UIAudioBusDesc Desc, std::string* ErrorOut = nullptr);
    [[nodiscard]] float busVolume(std::string_view Bus) const noexcept;  // 级联乘积; 未知 → 1
    [[nodiscard]] size_t busCount() const noexcept { return Buses.size(); }

    // ---- 音源生命周期(窗口开始/停止播放时调用) ----
    // @return false = Exclusive 抢占失败(窗口不应播放).
    bool beginAudio(UIWindow& Window);
    void endAudio(UIWindow& Window);
    void requestExclusive(UIWindow& Window);
    void releaseExclusive(UIWindow& Window);

    [[nodiscard]] float volumeFor(UIWindow const& Window) const noexcept;
    [[nodiscard]] bool isSuspended(UIWindow const& Window) const noexcept;
    [[nodiscard]] bool isDucked(UIWindow const& Window) const noexcept;
    [[nodiscard]] UIWindow* audioFocus() const noexcept { return AudioFocusWindow; }
    [[nodiscard]] bool isPaused(UIWindow const& Window) const noexcept;
    void togglePaused(UIWindow& Window);

    // ---- 全屏互斥 ----
    bool requestFullscreen(UIWindow& Window);   // 同组旧者退出(触发事件)
    void exitFullscreen(UIWindow& Window);
    [[nodiscard]] UIWindow* fullscreenOf(std::string_view Group) const noexcept;

    // ---- 媒体键目标(§3.4) ----
    void setActiveWindow(UIWindow* Window) noexcept { ActiveWindow = Window; }
    [[nodiscard]] UIWindow* mediaTarget() const noexcept;

    // 事件钩子(由 UIApplication 接线: audio.focus.changed topic).
    Delegate<void(UIWindow&)> OnAudioFocusChanged;

private:
    struct SourceState
    {
        bool Active{false};
        bool Exclusive{false};
        bool Suspended{false};
        bool Ducking{false};
        bool Paused{false};
        uint64_t StartSequence{0};
    };

    // 总线内重算仲裁(任何 begin/end/request 后).
    void recomputeBus(std::string_view Bus);
    // 触发音频焦点事件; @return true = 默认行为生效(§3.4).
    bool fireFocusEvent(UIWindow& Window, EWindowEvent Event);
    [[nodiscard]] std::string const& busOf(UIWindow const& Window) const noexcept;

    std::unordered_map<std::string, UIAudioBusDesc> Buses;
    std::unordered_map<UIWindow*, SourceState> Sources;
    std::unordered_map<std::string, UIWindow*> FullscreenGroups;
    UIWindow* AudioFocusWindow{nullptr};
    UIWindow* ActiveWindow{nullptr};
    uint64_t SourceSequence{0};
};

} // namespace caelum::ui
