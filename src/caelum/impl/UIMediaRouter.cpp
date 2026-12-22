// UIMediaRouter.cpp — 媒体路由实现(补充方案 §3.4).
//
// 仲裁域 = 音频总线: Concurrent 不参与也不受压; Auto 在存在
// DuckOthers/Exclusive 活跃源时被 duck; DuckOthers 压制本总线非
// Concurrent 源; Exclusive 同总线同时至多一个, priority 大者胜(相等
// 后请求者胜), 败者触发 on_audio_focus_loss(返回 false 阻止默认暂停)。
// 全屏组同组互斥; 媒体键目标按 活跃 → 音频焦点 → 最近媒体 兜底。

#include <caelum/UIMediaRouter.hpp>

#include <algorithm>

namespace caelum::ui {

namespace {

// 总线音量级联(防环: 沿 parent 链最多总线数个节点).
float cascadeVolume(std::unordered_map<std::string, UIAudioBusDesc> const& Buses,
                    std::string_view Bus) {
    float Volume = 1.0f;
    size_t Guard = Buses.size() + 1;
    std::string Current(Bus);
    while (Guard-- > 0)
    {
        auto It = Buses.find(Current);
        if (It == Buses.end())
        {
            break;
        }
        Volume *= It->second.Volume;
        if (It->second.Parent.empty())
        {
            break;
        }
        Current = It->second.Parent;
    }
    return Volume;
}

} // namespace

bool UIMediaRouter::addBus(UIAudioBusDesc Desc, std::string* ErrorOut)
{
    if (Desc.Id.empty())
    {
        if (ErrorOut)
        {
            *ErrorOut = "总线 id 不能为空";
        }
        return false;
    }
    // 成环检测: 沿既有 parent 链与 Desc.Parent 检查.
    {
        std::string Cursor = Desc.Parent;
        size_t Guard = Buses.size() + 2;
        while (Guard-- > 0 && !Cursor.empty())
        {
            if (Cursor == Desc.Id)
            {
                if (ErrorOut)
                {
                    *ErrorOut = "总线 parent 成环: " + Desc.Id;
                }
                return false;
            }
            auto It = Buses.find(Cursor);
            if (It == Buses.end())
            {
                break;   // parent 尚未注册: 允许先挂后补, 级联期安全防护
            }
            Cursor = It->second.Parent;
        }
    }
    Buses.insert_or_assign(Desc.Id, std::move(Desc));
    return true;
}

float UIMediaRouter::busVolume(std::string_view Bus) const noexcept
{
    return cascadeVolume(Buses, Bus);
}

std::string const& UIMediaRouter::busOf(UIWindow const& Window) const noexcept
{
    return Window.schema().Audio.Bus;
}

bool UIMediaRouter::beginAudio(UIWindow& Window)
{
    SourceState& State = Sources[&Window];
    State.Active = true;
    // Exclusive 策略即独占声明(§3.4); requestExclusive 用于运行时升级.
    State.Exclusive = Window.schema().Audio.Policy == EAudioPolicy::Exclusive;
    State.StartSequence = ++SourceSequence;
    recomputeBus(busOf(Window));
    if (State.Suspended)
    {
        return false;   // Exclusive 抢占失败: 不应播放
    }
    return true;
}

void UIMediaRouter::endAudio(UIWindow& Window)
{
    auto It = Sources.find(&Window);
    if (It == Sources.end())
    {
        return;
    }
    std::string const Bus = busOf(Window);
    if (It->second.Exclusive && AudioFocusWindow == &Window)
    {
        AudioFocusWindow = nullptr;
        OnAudioFocusChanged(Window);
    }
    Sources.erase(It);
    recomputeBus(Bus);
}

void UIMediaRouter::requestExclusive(UIWindow& Window)
{
    SourceState& State = Sources[&Window];
    if (!State.Active)
    {
        State.Active = true;
        State.StartSequence = ++SourceSequence;
    }
    State.Exclusive = true;
    recomputeBus(busOf(Window));
}

void UIMediaRouter::releaseExclusive(UIWindow& Window)
{
    auto It = Sources.find(&Window);
    if (It == Sources.end())
    {
        return;
    }
    It->second.Exclusive = false;
    recomputeBus(busOf(Window));
}

float UIMediaRouter::volumeFor(UIWindow const& Window) const noexcept
{
    auto It = Sources.find(const_cast<UIWindow*>(&Window));
    float const Base = busVolume(busOf(Window)) * Window.schema().Audio.Volume *
                       (Window.isMuted() ? 0.0f : 1.0f);
    if (It == Sources.end() || !It->second.Active)
    {
        return Base;
    }
    if (It->second.Suspended)
    {
        return 0.0f;
    }
    if (It->second.Ducking)
    {
        return Base * Window.schema().Audio.DuckVolume;
    }
    return Base;
}

bool UIMediaRouter::isSuspended(UIWindow const& Window) const noexcept
{
    auto It = Sources.find(const_cast<UIWindow*>(&Window));
    return It != Sources.end() && It->second.Suspended;
}

bool UIMediaRouter::isDucked(UIWindow const& Window) const noexcept
{
    auto It = Sources.find(const_cast<UIWindow*>(&Window));
    return It != Sources.end() && It->second.Ducking;
}

bool UIMediaRouter::isPaused(UIWindow const& Window) const noexcept
{
    auto It = Sources.find(const_cast<UIWindow*>(&Window));
    return It != Sources.end() && It->second.Paused;
}

void UIMediaRouter::togglePaused(UIWindow& Window)
{
    Sources[&Window].Paused = !Sources[&Window].Paused;
}

void UIMediaRouter::recomputeBus(std::string_view Bus)
{
    // 收集该总线活跃音源.
    std::vector<std::pair<UIWindow*, SourceState*>> Actives;
    for (auto& [Window, State] : Sources)
    {
        if (State.Active && busOf(*Window) == Bus)
        {
            Actives.emplace_back(Window, &State);
        }
    }
    // 最强声明者: Exclusive 赢家, 否则最高 priority 的 DuckOthers.
    UIWindow* Claimer = nullptr;
    SourceState* ClaimerState = nullptr;
    for (auto& [Window, State] : Actives)
    {
        if (State->Exclusive &&
            (!ClaimerState || !ClaimerState->Exclusive ||
             Window->schema().Audio.Priority > Claimer->schema().Audio.Priority ||
             (Window->schema().Audio.Priority == Claimer->schema().Audio.Priority &&
              State->StartSequence > ClaimerState->StartSequence)))
        {
            Claimer = Window;
            ClaimerState = State;
        }
    }
    if (!ClaimerState || !ClaimerState->Exclusive)
    {
        // 无 Exclusive 赢家: 找最高 priority 的 DuckOthers.
        Claimer = nullptr;
        ClaimerState = nullptr;
        for (auto& [Window, State] : Actives)
        {
            if (Window->schema().Audio.Policy == EAudioPolicy::DuckOthers &&
                (!ClaimerState ||
                 Window->schema().Audio.Priority > Claimer->schema().Audio.Priority ||
                 (Window->schema().Audio.Priority == Claimer->schema().Audio.Priority &&
                  State->StartSequence > ClaimerState->StartSequence)))
            {
                Claimer = Window;
                ClaimerState = State;
            }
        }
    }
    bool const HasExclusive = ClaimerState && ClaimerState->Exclusive;
    for (auto& [Window, State] : Actives)
    {
        bool const IsClaimer = Window == Claimer;
        if (HasExclusive && State->Exclusive && !IsClaimer)
        {
            // Exclusive 败者: 默认暂停, 处理器返回 false 可阻止(§3.4).
            if (!State->Suspended)
            {
                State->Suspended = fireFocusEvent(*Window, EWindowEvent::AudioFocusLoss);
                if (State->Suspended)
                {
                    OnAudioFocusChanged(*Window);
                }
            }
        }
        else if (Claimer && !IsClaimer &&
                 Window->schema().Audio.Policy != EAudioPolicy::Concurrent &&
                 Window->schema().Audio.Policy != EAudioPolicy::Exclusive)
        {
            // DuckOthers/Auto 被压到 duck_volume; Exclusive 败者走挂起/否决
            // 分支, 否决后按原音量继续(§3.4).
            State->Ducking = true;
        }
        else
        {
            State->Ducking = false;
        }
    }
    // 音频焦点指针与恢复.
    UIWindow* const NewFocus = HasExclusive ? Claimer : nullptr;
    if (NewFocus != AudioFocusWindow)
    {
        UIWindow* const OldFocus = AudioFocusWindow;
        AudioFocusWindow = NewFocus;
        if (OldFocus)
        {
            OnAudioFocusChanged(*OldFocus);
        }
        if (NewFocus)
        {
            fireFocusEvent(*NewFocus, EWindowEvent::AudioFocusGain);
            OnAudioFocusChanged(*NewFocus);
        }
    }
    // 不再被压制后解除挂起(源仍在播放即恢复).
    for (auto& [Window, State] : Actives)
    {
        if (State->Suspended && !HasExclusive)
        {
            State->Suspended = false;
        }
        if (State->Suspended && State->Exclusive && Window == Claimer)
        {
            State->Suspended = false;
        }
    }
}

bool UIMediaRouter::fireFocusEvent(UIWindow& Window, EWindowEvent Event)
{
    // 默认行为 = 暂停: 事件处理器返回 false 阻止默认(补充方案 §3.4);
    // fireEvent 返回 true = 无处理器或处理器放行 → 默认生效.
    return Window.fireEvent(Event);
}

bool UIMediaRouter::requestFullscreen(UIWindow& Window)
{
    std::string const Group = Window.schema().FullscreenGroup;   // 空 = 全局互斥组
    auto It = FullscreenGroups.find(Group);
    if (It != FullscreenGroups.end())
    {
        UIWindow* const Existing = It->second;
        if (Existing == &Window)
        {
            return true;   // 已是本窗口全屏
        }
        // 同组互斥: 旧者退出(触发 on_fullscreen_change).
        It->second = nullptr;
        if (Existing)
        {
            Existing->fireEvent(EWindowEvent::FullscreenChange);
        }
    }
    FullscreenGroups.insert_or_assign(Group, &Window);
    Window.fireEvent(EWindowEvent::FullscreenChange);
    return true;
}

void UIMediaRouter::exitFullscreen(UIWindow& Window)
{
    for (auto It = FullscreenGroups.begin(); It != FullscreenGroups.end(); ++It)
    {
        if (It->second == &Window)
        {
            It->second = nullptr;
            Window.fireEvent(EWindowEvent::FullscreenChange);
            return;
        }
    }
}

UIWindow* UIMediaRouter::fullscreenOf(std::string_view Group) const noexcept
{
    auto It = FullscreenGroups.find(std::string(Group));
    return It != FullscreenGroups.end() ? It->second : nullptr;
}

UIWindow* UIMediaRouter::mediaTarget() const noexcept
{
    // ① 活跃窗口(含媒体且 scope 允许).
    if (ActiveWindow && Sources.contains(ActiveWindow) &&
        ActiveWindow->schema().MediaKeysScope != EMediaKeysScope::None)
    {
        return ActiveWindow;
    }
    // ② 最近音频焦点窗口(scope=Global).
    if (AudioFocusWindow && AudioFocusWindow->schema().MediaKeysScope == EMediaKeysScope::Global)
    {
        return AudioFocusWindow;
    }
    // ③ 最近播放过的媒体窗口(scope=Global).
    UIWindow* Latest = nullptr;
    uint64_t LatestSequence = 0;
    for (auto const& [Window, State] : Sources)
    {
        if (!State.Active || Window->schema().MediaKeysScope != EMediaKeysScope::Global)
        {
            continue;
        }
        if (State.StartSequence >= LatestSequence)
        {
            Latest = Window;
            LatestSequence = State.StartSequence;
        }
    }
    return Latest;
}

} // namespace caelum::ui
