// UIShortcut.hpp — 快捷键表(补充方案 §3.2).
//
// 键语法: [Ctrl+][Alt+][Shift+][Win+]Key, Key 为 EKey 键名(F1…F12、
// Space、Backspace、方向键、A-Z、0-9 等; 别名 Enter/Esc/Win/Super)。
// 解析优先级 Widget > Window > Workspace > Global; 同 scope 同 keys =
// 校验错误(重复注册被拒)。scope 枚举名 PascalCase("Global" 等)与
// fromAdt 名称表一致。

#pragma once
#include <infra/common/Export.hpp>

#include <caelum/Delegate.hpp>
#include <caelum/Events.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace caelum::ui {

class UIWindow;

// 快捷键作用域(越具体优先级越高).
enum class EShortcutScope : uint8_t
{
    Global,     // "Global"
    Workspace,  // "Workspace"
    Window,     // "Window"
    Widget,     // "Widget"
};

struct UIShortcutDesc
{
    std::string Keys;                       // "keys": "Ctrl+O"
    EShortcutScope Scope{EShortcutScope::Workspace};  // "scope"
    std::string Command;                    // "command": 命令 id(与 handler 二选一)
    std::string Handler;                    // "handler": 处理器 id(与 command 二选一)
    std::string Window;                     // "window": 限定窗口 key/tag, 空 = 不限定
    bool Repeat{false};                     // "repeat": 长按连续触发
};

/**
 * @brief 解析快捷键串.
 * @param Text 键串, 如 "Ctrl+Shift+O";
 * @param OutKey 输出物理键位;
 * @param OutModifiers 输出修饰位;
 * @return 是否解析成功.
 */
PICTOR_CORE_API bool parseShortcutKeys(std::string_view Text, EKey& OutKey,
                                       EKeyModifier& OutModifiers) noexcept;

class PICTOR_CORE_API UIShortcutManager
{
public:
    UIShortcutManager() = default;

    // 注册; 键串非法 / 同 scope 同 keys 重复 → 拒绝并输出错误.
    bool addShortcut(UIShortcutDesc Desc, std::string* ErrorOut = nullptr);

    // 按键匹配: 按 scope 优先级找首个匹配(修饰位/键位全等; Repeat=false
    // 时忽略长按重复); ActiveWindow 供 Widget/Window scope 与窗口限定匹配.
    // 命中后经 OnInvoke 回调执行, 返回是否命中.
    bool dispatch(UIKeyEvent const& Event, UIWindow const* ActiveWindow);

    // 命中回调(由 UIApplication 接线: 内置命令 / 处理器注册表).
    // 单槽; 返回是否已处理.
    std::function<bool(UIShortcutDesc const&)> OnInvoke;

    [[nodiscard]] size_t count() const noexcept { return Shortcuts.size(); }

private:
    struct ParsedShortcut
    {
        UIShortcutDesc Desc;
        EKey Key{EKey::None};
        EKeyModifier Modifiers{EKeyModifier::None};
    };

    // 匹配 scope 优先级(Widget > Window > Workspace > Global); 同 scope
    // 内按注册顺序(重复已在注册期拒绝).
    std::vector<ParsedShortcut> Shortcuts;
};

} // namespace caelum::ui
