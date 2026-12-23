// UIEventBinding.hpp — 控件级 JSON 事件绑定(补充方案 §2.3).
//
// 控件公共属性新增 "events" 对象: { "on-click": "handler_id", ... }。
// 处理器 id 经 UIHandlerRegistry 注册; 路由层在虚拟钩子后调用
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
    // 指针/焦点(路由层驱动)
    Click,        // "on-click"
    DoubleClick,  // "on-double-click"
    Pressed,      // "on-pressed"
    Up,           // "on-up"
    HoverEnter,   // "on-hover-enter"
    HoverLeave,   // "on-hover-leave"
    Focus,        // "on-focus"
    Blur,         // "on-blur"
    // 值类事件(控件自身驱动)
    Change,           // "on-change": 值变化
    Commit,           // "on-commit": 拖动提交
    Submit,           // "on-submit": 回车提交
    Scroll,           // "on-scroll"
    Ready,            // "on-ready"
    Loaded,           // "on-load"
    Error,            // "on-error"
    Expand,           // "on-expand"
    Select,           // "on-select"
    ItemClick,        // "on-item-click"
    SelectionChange,  // "on-selection-change"
    Play,             // "on-play"
    Pause,            // "on-pause"
    End,              // "on-end"
    TimeUpdate,       // "on-time-update"
    Pick,             // "on-pick"
    Hover,            // "on-hover"(拾取悬停)
    TextSelected,     // "on-text-selected"
    Copy,             // "on-copy"
    SearchResult,     // "on-search-result"
    CursorChange,     // "on-cursor-change"
    Undo,             // "on-undo"
    Redo,             // "on-redo"
    Save,             // "on-save"
    CameraChange,     // "on-camera-change"
    Resize,           // "on-resize"
};

inline constexpr size_t WidgetEventCount = 34;

// 控件事件上下文(值语义; Target 派发期有效).
struct UIWidgetEvent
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
