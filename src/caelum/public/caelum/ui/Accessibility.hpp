// Accessibility.hpp — 无障碍导出接口(§12.1): 接口先行, 平台桥接后置(设计 M5+).

#pragma once

#include <caelum/ui/UiTypes.hpp>

#include <string>
#include <vector>

namespace caelum::ui {

enum class EAccessibilityRole : std::uint8_t
{
    Unknown,
    Window,
    Button,
    StaticText,
    TextEdit,
    List,
    ListItem,
    Slider,
    CheckBox,
    ProgressBar,
    Image,
    ScrollBox,
    Dialog,
    Menu,
    MenuItem,
    Tooltip,
    TabList,
    Tab,
    Tree,
    TreeItem,
};

enum class EAccessibilityState : std::uint8_t
{
    Checked,
    Selected,
    Disabled,
    Expanded,
    Collapsed,
    ReadOnly,
};

struct AccessibilityNode
{
    EAccessibilityRole Role{EAccessibilityRole::Unknown};
    std::string Name;
    std::string Value;
    std::string Description;
    Rect Bounds{};   // 窗口逻辑坐标
    bool Focusable{false};
    std::vector<EAccessibilityState> States;
    std::vector<AccessibilityNode> Children;
};

// 平台桥接后端(可选依赖, 服务注册表注入; 空后端 = 不注册).
class IAccessibilityBackend
{
public:
    virtual ~IAccessibilityBackend() = default;
    virtual void PublishTree(AccessibilityNode const& Root) = 0;
    virtual void NotifyFocus(AccessibilityNode const& Node) = 0;
};

} // namespace caelum::ui
