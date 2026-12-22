// UiEventBinding.hpp — 控件级 JSON 事件绑定(补充方案 §2.3).
//
// 控件公共属性新增 "events" 对象: { "on_click": "handler_id", ... }。
// 处理器 id 经 UiHandlerRegistry 注册; 路由层在虚拟钩子未消费后调用
// (Dispatcher 接线见 impl/Dispatcher.cpp)。事件名必须与
// widgetEventFromName 的名称表一致 —— 反射按名字串查找, 运行时调用。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Math.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace caelum::ui {

class Widget;

// 控件级可绑定事件(JSON "events" 对象的键).
enum class EWidgetEvent : uint8_t
{
    Click,        // "on_click"
    DoubleClick,  // "on_double_click"
    Pressed,      // "on_pressed"
    Up,           // "on_up"
    HoverEnter,   // "on_hover_enter"
    HoverLeave,   // "on_hover_leave"
    Focus,        // "on_focus"
    Blur,         // "on_blur"
};

inline constexpr size_t WidgetEventCount = 8;

// 控件事件上下文(值语义; Target 派发期有效).
struct UiWidgetEvent
{
    Widget* Target{nullptr};
    EWidgetEvent Event{EWidgetEvent::Click};
    Point LocalPoint{};
};

/** @brief 事件枚举 → JSON 名字串(注册表约定; 反射调用依赖此表)。 */
PICTOR_CORE_API std::string_view widgetEventName(EWidgetEvent Event) noexcept;

/** @brief JSON 名字串 → 事件枚举; 未命中返回空。 */
PICTOR_CORE_API std::optional<EWidgetEvent> widgetEventFromName(std::string_view Name) noexcept;

} // namespace caelum::ui
