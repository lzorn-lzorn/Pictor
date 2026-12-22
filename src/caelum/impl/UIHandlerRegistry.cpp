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

inline constexpr WidgetEventNameEntry WidgetEventNames[] = {
    {"on_click", EWidgetEvent::Click},
    {"on_double_click", EWidgetEvent::DoubleClick},
    {"on_pressed", EWidgetEvent::Pressed},
    {"on_up", EWidgetEvent::Up},
    {"on_hover_enter", EWidgetEvent::HoverEnter},
    {"on_hover_leave", EWidgetEvent::HoverLeave},
    {"on_focus", EWidgetEvent::Focus},
    {"on_blur", EWidgetEvent::Blur},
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
