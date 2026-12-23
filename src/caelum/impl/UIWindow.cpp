// UIWindow.cpp — 运行时窗口对象 + 窗口事件名字表(反射约定).

#include <caelum/UIWindow.hpp>

#include <caelum/Root.hpp>
#include <caelum/UIHandlerRegistry.hpp>

#include <optional>

namespace caelum::ui {

namespace {

struct WindowEventNameEntry
{
    std::string_view Name;
    EWindowEvent Event;
};

// JSON "events" 键 ↔ 窗口事件; 名字串与代码必须一致(反射调用).
// 规范名 kebab-case("on-drop-file"); 旧 snake_case 键保留兼容.
inline constexpr WindowEventNameEntry WindowEventNames[] = {
    {"on-open", EWindowEvent::Open},
    {"on-close", EWindowEvent::Close},
    {"on-show", EWindowEvent::Show},
    {"on-hide", EWindowEvent::Hide},
    {"on-minimize", EWindowEvent::Minimize},
    {"on-maximize", EWindowEvent::Maximize},
    {"on-restore", EWindowEvent::Restore},
    {"on-focus", EWindowEvent::Focus},
    {"on-blur", EWindowEvent::Blur},
    {"on-resize", EWindowEvent::Resize},
    {"on-move", EWindowEvent::Move},
    {"on-drop-file", EWindowEvent::DropFile},
    {"on-fullscreen-change", EWindowEvent::FullscreenChange},
    {"on-audio-focus-gain", EWindowEvent::AudioFocusGain},
    {"on-audio-focus-loss", EWindowEvent::AudioFocusLoss},
    {"on-destroy", EWindowEvent::Destroy},
    // 旧名(兼容)
    {"on_open", EWindowEvent::Open},
    {"on_close", EWindowEvent::Close},
    {"on_show", EWindowEvent::Show},
    {"on_hide", EWindowEvent::Hide},
    {"on_minimize", EWindowEvent::Minimize},
    {"on_maximize", EWindowEvent::Maximize},
    {"on_restore", EWindowEvent::Restore},
    {"on_focus", EWindowEvent::Focus},
    {"on_blur", EWindowEvent::Blur},
    {"on_resize", EWindowEvent::Resize},
    {"on_move", EWindowEvent::Move},
    {"on_drop_file", EWindowEvent::DropFile},
    {"on_fullscreen_change", EWindowEvent::FullscreenChange},
    {"on_audio_focus_gain", EWindowEvent::AudioFocusGain},
    {"on_audio_focus_loss", EWindowEvent::AudioFocusLoss},
    {"on_destroy", EWindowEvent::Destroy},
};

} // namespace

std::string_view windowEventName(EWindowEvent Event) noexcept
{
    for (WindowEventNameEntry const& Entry : WindowEventNames)
    {
        if (Entry.Event == Event)
        {
            return Entry.Name;
        }
    }
    return {};
}

std::optional<EWindowEvent> windowEventFromName(std::string_view Name) noexcept
{
    for (WindowEventNameEntry const& Entry : WindowEventNames)
    {
        if (Entry.Name == Name)
        {
            return Entry.Event;
        }
    }
    return std::nullopt;
}

UIWindow::UIWindow(UIWindowSchema Schema, std::string Key, uint32_t Instance)
    : SchemaValue(std::move(Schema))
    , KeyValue(std::move(Key))
    , InstanceValue(Instance)
{
    ZorderValue = SchemaValue.Zorder;
    AudioMuted = SchemaValue.Audio.Muted;
    PositionValue = {SchemaValue.Position.x(), SchemaValue.Position.y()};
}

UIWindow::~UIWindow() = default;

void UIWindow::attachRoot(std::unique_ptr<Widget> RootWidget)
{
    WindowRoot = std::make_unique<UIRoot>();
    WindowRoot->setLogicalSize({SchemaValue.Size.x(), SchemaValue.Size.y()});
    if (RootWidget)
    {
        WindowRoot->attachChild(std::move(RootWidget));
    }
}

Size UIWindow::size() const noexcept
{
    return WindowRoot ? WindowRoot->logicalsize() : Size{SchemaValue.Size.x(), SchemaValue.Size.y()};
}

void UIWindow::setSize(Size Value) noexcept
{
    if (WindowRoot)
    {
        WindowRoot->setLogicalSize(Value);
    }
}

void UIWindow::setPosition(Point Value) noexcept
{
    PositionValue = Value;
}

bool UIWindow::fireEvent(EWindowEvent Event)
{
    return UIHandlerRegistry::instance().invokeWindow(*this, Event);
}

} // namespace caelum::ui
