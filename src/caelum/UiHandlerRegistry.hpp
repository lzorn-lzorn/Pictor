// UiHandlerRegistry.hpp — 处理器注册表(补充方案 §2.3/§3.2).
//
// json 里的事件/处理器引用都是名字串(如 "on_close": "handler_id"),
// 运行时经本注册表按名字串查找并调用 —— 与 UiWidgetRegistry 的类型名
// 反射同一约定: 名字串必须与代码注册名完全一致。
//
// 三类处理器:
//   * 窗口级事件处理器 bool(UiWindow&, EWindowEvent): 返回 false 阻止
//     默认行为(关闭/默认暂停); 未注册 → true(放行).
//   * 控件级事件处理器 bool(UiWidgetEvent const&): 返回 true = 已消费,
//     停止冒泡; 未注册 → false.
//   * 命令处理器 void(UiWindow&): 快捷键 command 的落点.
//
// 线程模型: 注册/调用均限定 UI 主线程(数据禁锢 §15.3)。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/UiEventBinding.hpp>
#include <caelum/UiWindow.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace caelum::ui {

class PICTOR_CORE_API UiHandlerRegistry
{
public:
    static UiHandlerRegistry& instance() noexcept;

    UiHandlerRegistry(UiHandlerRegistry const&) = delete;
    UiHandlerRegistry& operator=(UiHandlerRegistry const&) = delete;

    // ---- 窗口级事件处理器 ----
    // 同名 id 重复注册 = 覆盖(后注册生效).
    void registerWindowHandler(std::string_view HandlerId,
                               std::function<bool(UiWindow&, EWindowEvent)> Handler);
    void unregisterWindowHandler(std::string_view HandlerId) noexcept;

    // 调用; 未注册返回 true(默认放行, 如允许关闭).
    bool invokeWindow(UiWindow& Window, EWindowEvent Event);

    // ---- 控件级事件处理器 ----
    void registerWidgetHandler(std::string_view HandlerId,
                               std::function<bool(UiWidgetEvent const&)> Handler);
    void unregisterWidgetHandler(std::string_view HandlerId) noexcept;

    // 调用; 未注册返回 false(默认未消费).
    bool invokeWidget(UiWidgetEvent const& Event);

    // ---- 命令处理器(快捷键 command / 动作表) ----
    void registerCommandHandler(std::string_view HandlerId,
                                std::function<void(UiWindow&)> Handler);
    void unregisterCommandHandler(std::string_view HandlerId) noexcept;

    // 调用; 未注册返回 false.
    bool invokeCommand(std::string_view HandlerId, UiWindow& Window);

    // 诊断/测试.
    [[nodiscard]] size_t windowHandlerCount() const noexcept { return WindowHandlers.size(); }
    [[nodiscard]] size_t widgetHandlerCount() const noexcept { return WidgetHandlers.size(); }
    [[nodiscard]] bool hasWindowHandler(std::string_view HandlerId) const noexcept;
    [[nodiscard]] bool hasWidgetHandler(std::string_view HandlerId) const noexcept;

private:
    UiHandlerRegistry() = default;

    std::unordered_map<std::string, std::function<bool(UiWindow&, EWindowEvent)>> WindowHandlers;
    std::unordered_map<std::string, std::function<bool(UiWidgetEvent const&)>> WidgetHandlers;
    std::unordered_map<std::string, std::function<void(UiWindow&)>> CommandHandlers;
};

// Dispatcher 调用入口: 目标控件的 JSON 事件处理器(未注册/未绑定 → false).
PICTOR_CORE_API bool invokeWidgetHandler(Widget& Target, EWidgetEvent Event, Point LocalPoint);

} // namespace caelum::ui
