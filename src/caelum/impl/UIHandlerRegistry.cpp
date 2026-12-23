// UIHandlerRegistry.cpp — 处理器注册表实现 + 控件事件名字表(反射约定).

#include <caelum/UIHandlerRegistry.hpp>

#include <caelum/widgets/Widget.hpp>

namespace caelum::ui {

namespace {

struct WidgetEventNameEntry
{
    std::string_view Name;
    EWidgetEvent Event;
};

// 规范名 kebab-case("on-click"); 旧 snake_case 键保留兼容.
inline constexpr WidgetEventNameEntry WidgetEventNames[] = {
    {"on-click", EWidgetEvent::Click},
    {"on-double-click", EWidgetEvent::DoubleClick},
    {"on-pressed", EWidgetEvent::Pressed},
    {"on-up", EWidgetEvent::Up},
    {"on-hover-enter", EWidgetEvent::HoverEnter},
    {"on-hover-leave", EWidgetEvent::HoverLeave},
    {"on-focus", EWidgetEvent::Focus},
    {"on-blur", EWidgetEvent::Blur},
    {"on-change", EWidgetEvent::Change},
    {"on-commit", EWidgetEvent::Commit},
    {"on-submit", EWidgetEvent::Submit},
    {"on-scroll", EWidgetEvent::Scroll},
    {"on-ready", EWidgetEvent::Ready},
    {"on-load", EWidgetEvent::Loaded},
    {"on-error", EWidgetEvent::Error},
    {"on-expand", EWidgetEvent::Expand},
    {"on-select", EWidgetEvent::Select},
    {"on-item-click", EWidgetEvent::ItemClick},
    {"on-selection-change", EWidgetEvent::SelectionChange},
    {"on-play", EWidgetEvent::Play},
    {"on-pause", EWidgetEvent::Pause},
    {"on-end", EWidgetEvent::End},
    {"on-time-update", EWidgetEvent::TimeUpdate},
    {"on-pick", EWidgetEvent::Pick},
    {"on-hover", EWidgetEvent::Hover},
    {"on-text-selected", EWidgetEvent::TextSelected},
    {"on-copy", EWidgetEvent::Copy},
    {"on-search-result", EWidgetEvent::SearchResult},
    {"on-cursor-change", EWidgetEvent::CursorChange},
    {"on-undo", EWidgetEvent::Undo},
    {"on-redo", EWidgetEvent::Redo},
    {"on-save", EWidgetEvent::Save},
    {"on-camera-change", EWidgetEvent::CameraChange},
    {"on-resize", EWidgetEvent::Resize},
    // 旧名(兼容)
    {"on_click", EWidgetEvent::Click},
    {"on_double_click", EWidgetEvent::DoubleClick},
    {"on_pressed", EWidgetEvent::Pressed},
    {"on_up", EWidgetEvent::Up},
    {"on_hover_enter", EWidgetEvent::HoverEnter},
    {"on_hover_leave", EWidgetEvent::HoverLeave},
    {"on_focus", EWidgetEvent::Focus},
    {"on_blur", EWidgetEvent::Blur},
    {"on_change", EWidgetEvent::Change},
    {"on_commit", EWidgetEvent::Commit},
    {"on_submit", EWidgetEvent::Submit},
    {"on_scroll", EWidgetEvent::Scroll},
    {"on_ready", EWidgetEvent::Ready},
    {"on_load", EWidgetEvent::Loaded},
    {"on_error", EWidgetEvent::Error},
    {"on_expand", EWidgetEvent::Expand},
    {"on_select", EWidgetEvent::Select},
    {"on_item_click", EWidgetEvent::ItemClick},
    {"on_selection_change", EWidgetEvent::SelectionChange},
    {"on_play", EWidgetEvent::Play},
    {"on_pause", EWidgetEvent::Pause},
    {"on_end", EWidgetEvent::End},
    {"on_time_update", EWidgetEvent::TimeUpdate},
    {"on_pick", EWidgetEvent::Pick},
    {"on_text_selected", EWidgetEvent::TextSelected},
    {"on_copy", EWidgetEvent::Copy},
    {"on_search_result", EWidgetEvent::SearchResult},
    {"on_cursor_change", EWidgetEvent::CursorChange},
    {"on_undo", EWidgetEvent::Undo},
    {"on_redo", EWidgetEvent::Redo},
    {"on_save", EWidgetEvent::Save},
    {"on_camera_change", EWidgetEvent::CameraChange},
    {"on_resize", EWidgetEvent::Resize},
};

} // namespace

std::string_view widgetEventName(EWidgetEvent Event) noexcept
{
    for (WidgetEventNameEntry const& Entry : WidgetEventNames)
    {
        if (Entry.Event == Event)
        {
            return Entry.Name;
        }
    }
    return {};
}

std::optional<EWidgetEvent> widgetEventFromName(std::string_view Name) noexcept
{
    for (WidgetEventNameEntry const& Entry : WidgetEventNames)
    {
        if (Entry.Name == Name)
        {
            return Entry.Event;
        }
    }
    return std::nullopt;
}

UIHandlerRegistry& UIHandlerRegistry::instance() noexcept
{
    static UIHandlerRegistry Registry;
    return Registry;
}

void UIHandlerRegistry::registerWindowHandler(
    std::string_view HandlerId, std::function<bool(UIWindow&, EWindowEvent)> Handler)
{
    if (HandlerId.empty())
    {
        return;
    }
    WindowHandlers.insert_or_assign(std::string(HandlerId), std::move(Handler));
}

void UIHandlerRegistry::unregisterWindowHandler(std::string_view HandlerId) noexcept
{
    WindowHandlers.erase(std::string(HandlerId));
}

bool UIHandlerRegistry::invokeWindow(UIWindow& Window, EWindowEvent Event)
{
    std::string_view const HandlerId = resolve(Window.schema().EventHandlers[static_cast<size_t>(Event)]);
    if (HandlerId.empty())
    {
        return true;   // 未绑定处理器: 默认放行
    }
    auto It = WindowHandlers.find(std::string(HandlerId));
    if (It == WindowHandlers.end())
    {
        return true;   // 引用未注册处理器: 默认放行(加载期已告警)
    }
    return It->second(Window, Event);
}

void UIHandlerRegistry::registerWidgetHandler(
    std::string_view HandlerId, std::function<bool(UIWidgetEvent const&)> Handler)
{
    if (HandlerId.empty())
    {
        return;
    }
    WidgetHandlers.insert_or_assign(std::string(HandlerId), std::move(Handler));
}

void UIHandlerRegistry::unregisterWidgetHandler(std::string_view HandlerId) noexcept
{
    WidgetHandlers.erase(std::string(HandlerId));
}

bool UIHandlerRegistry::invokeWidget(UIWidgetEvent const& Event)
{
    if (!Event.Target)
    {
        return false;
    }
    StringId const HandlerId = Event.Target->widgetHandler(Event.Event);
    if (!HandlerId.isValid())
    {
        return false;
    }
    auto It = WidgetHandlers.find(std::string(resolve(HandlerId)));
    if (It == WidgetHandlers.end())
    {
        return false;   // 引用未注册处理器: 未消费
    }
    return It->second(Event);
}

void UIHandlerRegistry::registerCommandHandler(
    std::string_view HandlerId, std::function<void(UIWindow&)> Handler)
{
    if (HandlerId.empty())
    {
        return;
    }
    CommandHandlers.insert_or_assign(std::string(HandlerId), std::move(Handler));
}

void UIHandlerRegistry::unregisterCommandHandler(std::string_view HandlerId) noexcept
{
    CommandHandlers.erase(std::string(HandlerId));
}

bool UIHandlerRegistry::invokeCommand(std::string_view HandlerId, UIWindow& Window)
{
    auto It = CommandHandlers.find(std::string(HandlerId));
    if (It == CommandHandlers.end())
    {
        return false;
    }
    It->second(Window);
    return true;
}

bool UIHandlerRegistry::hasWindowHandler(std::string_view HandlerId) const noexcept
{
    return WindowHandlers.contains(std::string(HandlerId));
}

bool UIHandlerRegistry::hasWidgetHandler(std::string_view HandlerId) const noexcept
{
    return WidgetHandlers.contains(std::string(HandlerId));
}

bool invokeWidgetHandler(Widget& Target, EWidgetEvent Event, Point LocalPoint)
{
    return UIHandlerRegistry::instance().invokeWidget({&Target, Event, LocalPoint});
}

} // namespace caelum::ui
