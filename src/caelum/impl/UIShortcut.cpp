// UIShortcut.cpp — 快捷键表实现(补充方案 §3.2).
//
// 键语法: [Ctrl+][Alt+][Shift+][Win+]Key; 别名 Enter=Return、Esc=Escape、
// Super=Win、数字 0-9=D0-D9。解析优先级 Widget > Window > Workspace >
// Global; 同 scope 同 keys 注册即拒绝。

#include <caelum/UIShortcut.hpp>

#include <caelum/UIWindow.hpp>

#include <cctype>
#include <optional>

namespace caelum::ui {

namespace {

struct KeyNameEntry
{
    std::string_view Name;
    EKey Key;
};

inline constexpr KeyNameEntry KeyNames[] = {
    {"Tab", EKey::Tab},       {"Return", EKey::Return}, {"Escape", EKey::Escape},
    {"Space", EKey::Space},   {"Backspace", EKey::Backspace}, {"Delete", EKey::Delete},
    {"Insert", EKey::Insert}, {"Home", EKey::Home},     {"End", EKey::End},
    {"PageUp", EKey::PageUp}, {"PageDown", EKey::PageDown},
    {"Left", EKey::Left},     {"Right", EKey::Right},   {"Up", EKey::Up},
    {"Down", EKey::Down},
    {"A", EKey::A}, {"B", EKey::B}, {"C", EKey::C}, {"D", EKey::D}, {"E", EKey::E},
    {"F", EKey::F}, {"G", EKey::G}, {"H", EKey::H}, {"I", EKey::I}, {"J", EKey::J},
    {"K", EKey::K}, {"L", EKey::L}, {"M", EKey::M}, {"N", EKey::N}, {"O", EKey::O},
    {"P", EKey::P}, {"Q", EKey::Q}, {"R", EKey::R}, {"S", EKey::S}, {"T", EKey::T},
    {"U", EKey::U}, {"V", EKey::V}, {"W", EKey::W}, {"X", EKey::X}, {"Y", EKey::Y},
    {"Z", EKey::Z},
    {"0", EKey::D0}, {"1", EKey::D1}, {"2", EKey::D2}, {"3", EKey::D3}, {"4", EKey::D4},
    {"5", EKey::D5}, {"6", EKey::D6}, {"7", EKey::D7}, {"8", EKey::D8}, {"9", EKey::D9},
    {"F1", EKey::F1}, {"F2", EKey::F2}, {"F3", EKey::F3}, {"F4", EKey::F4},
    {"F5", EKey::F5}, {"F6", EKey::F6}, {"F7", EKey::F7}, {"F8", EKey::F8},
    {"F9", EKey::F9}, {"F10", EKey::F10}, {"F11", EKey::F11}, {"F12", EKey::F12},
};

// 别名优先匹配; 直接键名表兜底.
std::optional<EKey> keyFromName(std::string_view Name)
{
    if (Name == "Enter")
    {
        return EKey::Return;
    }
    if (Name == "Esc")
    {
        return EKey::Escape;
    }
    for (KeyNameEntry const& Entry : KeyNames)
    {
        if (Entry.Name == Name)
        {
            return Entry.Key;
        }
    }
    return std::nullopt;
}

std::optional<EKeyModifier> modifierFromToken(std::string_view Token)
{
    if (Token == "Ctrl" || Token == "Control")
    {
        return EKeyModifier::Control;
    }
    if (Token == "Alt")
    {
        return EKeyModifier::Alt;
    }
    if (Token == "Shift")
    {
        return EKeyModifier::Shift;
    }
    if (Token == "Win" || Token == "Super")
    {
        return EKeyModifier::Super;
    }
    return std::nullopt;
}

} // namespace

bool parseShortcutKeys(std::string_view Text, EKey& OutKey, EKeyModifier& OutModifiers) noexcept
{
    OutKey = EKey::None;
    OutModifiers = EKeyModifier::None;
    if (Text.empty())
    {
        return false;
    }
    size_t Start = 0;
    std::string_view KeyToken;
    while (Start < Text.size())
    {
        size_t const Plus = Text.find('+', Start);
        std::string_view const Token =
            Text.substr(Start, Plus == std::string_view::npos ? std::string_view::npos
                                                              : Plus - Start);
        if (Token.empty())
        {
            return false;
        }
        if (std::optional<EKeyModifier> Modifier = modifierFromToken(Token))
        {
            OutModifiers = OutModifiers | *Modifier;
        }
        else if (Plus == std::string_view::npos)
        {
            KeyToken = Token;   // 末段必须是键名
        }
        else
        {
            return false;   // 非末段出现非修饰符
        }
        if (Plus == std::string_view::npos)
        {
            break;
        }
        Start = Plus + 1;
    }
    if (KeyToken.empty())
    {
        return false;
    }
    std::optional<EKey> const Key = keyFromName(KeyToken);
    if (!Key)
    {
        return false;
    }
    OutKey = *Key;
    return true;
}

bool UIShortcutManager::addShortcut(UIShortcutDesc Desc, std::string* ErrorOut)
{
    if (Desc.Command.empty() == Desc.Handler.empty())
    {
        if (ErrorOut)
        {
            *ErrorOut = "command 与 handler 必须且只能给出一个";
        }
        return false;
    }
    ParsedShortcut Parsed;
    Parsed.Desc = std::move(Desc);
    if (!parseShortcutKeys(Parsed.Desc.Keys, Parsed.Key, Parsed.Modifiers))
    {
        if (ErrorOut)
        {
            *ErrorOut = "键串语法非法: " + Parsed.Desc.Keys;
        }
        return false;
    }
    // 同 scope 同 keys → 拒绝(§6).
    for (ParsedShortcut const& Existing : Shortcuts)
    {
        if (Existing.Desc.Scope == Parsed.Desc.Scope && Existing.Key == Parsed.Key &&
            Existing.Modifiers == Parsed.Modifiers)
        {
            if (ErrorOut)
            {
                *ErrorOut = "同 scope 同键位重复注册: " + Parsed.Desc.Keys;
            }
            return false;
        }
    }
    Shortcuts.push_back(std::move(Parsed));
    return true;
}

bool UIShortcutManager::dispatch(UIKeyEvent const& Event, UIWindow const* ActiveWindow)
{
    if (!Event.Down)
    {
        return false;
    }
    // scope 优先级: Widget > Window > Workspace > Global.
    static constexpr EShortcutScope ScopeOrder[] = {
        EShortcutScope::Widget, EShortcutScope::Window,
        EShortcutScope::Workspace, EShortcutScope::Global};
    for (EShortcutScope Scope : ScopeOrder)
    {
        for (ParsedShortcut const& Shortcut : Shortcuts)
        {
            if (Shortcut.Desc.Scope != Scope || Shortcut.Key != Event.Key ||
                Shortcut.Modifiers != Event.Modifiers)
            {
                continue;
            }
            if (Event.Repeat && !Shortcut.Desc.Repeat)
            {
                continue;
            }
            // Widget/Window scope 需要活跃窗口; Workspace/Global 不要求.
            if ((Scope == EShortcutScope::Widget || Scope == EShortcutScope::Window) &&
                !ActiveWindow)
            {
                continue;
            }
            // 窗口限定(§3.2): key 或 tag 匹配活跃窗口.
            if (!Shortcut.Desc.Window.empty())
            {
                if (!ActiveWindow)
                {
                    continue;
                }
                bool Matches = ActiveWindow->key() == Shortcut.Desc.Window;
                for (std::string const& Tag : ActiveWindow->schema().Tags)
                {
                    if (Tag == Shortcut.Desc.Window)
                    {
                        Matches = true;
                        break;
                    }
                }
                if (!Matches)
                {
                    continue;
                }
            }
            if (!OnInvoke)
            {
                return false;
            }
            return OnInvoke(Shortcut.Desc);
        }
    }
    return false;
}

} // namespace caelum::ui
