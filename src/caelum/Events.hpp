// Events.hpp — UI 事件词汇(§5.2): 值语义、无树指针.
//
// 引擎接入点 2: 引擎把平台事件翻译为 Ui*Event 注入 UiRoot(§6.1);
// 录制回放(§5.8)依赖 Sequence/frameId 透传与纯函数派发.

#pragma once

#include <caelum/UiTypes.hpp>

#include <cstdint>
#include <string_view>

namespace caelum::ui {

// 消费信号: 返回值唯一载体, 无 consumed 位(决策 D7, 参考实现 EventReply 原样).
struct EventReply
{
    bool Handled{false};

    [[nodiscard]] constexpr explicit operator bool() const noexcept { return Handled; }
};

inline constexpr EventReply EventReplyHandled{true};
inline constexpr EventReply EventReplyUnhandled{false};

enum class ERoutePhase : uint8_t
{
    Target,
    Bubble,
};

enum class EPointerAction : uint8_t
{
    Down,
    Up,
    Move,
    Scroll,
};

// 指针事件: 窗口逻辑坐标, 派发全程不变; Clicks 由平台提供(双击无需计时器).
struct UiPointerEvent
{
    EPointerAction Action{EPointerAction::Move};
    uint32_t Button{0};   // 平台按键编号(0 = 主键, 引擎翻译时归一化)
    uint8_t Clicks{1};
    float X{}, Y{};
    float ScrollX{}, ScrollY{};
    uint64_t Sequence{};
    uint64_t FrameId{};
    ERoutePhase Phase{ERoutePhase::Target};
};

// 键盘修饰位(Shift/Control/Alt/Super).
enum class EKeyModifier : uint16_t
{
    None = 0,
    Shift = 1u << 0,
    Control = 1u << 1,
    Alt = 1u << 2,
    Super = 1u << 3,
};

[[nodiscard]] constexpr EKeyModifier operator|(EKeyModifier L, EKeyModifier R) noexcept
{
    return static_cast<EKeyModifier>(static_cast<uint16_t>(L) | static_cast<uint16_t>(R));
}
[[nodiscard]] constexpr bool hasModifier(EKeyModifier Value, EKeyModifier Test) noexcept
{
    return (static_cast<uint16_t>(Value) & static_cast<uint16_t>(Test)) != 0;
}

// 物理键位(快捷键/动作表; 引擎翻译时映射).
enum class EKey : uint32_t
{
    None = 0,
    Tab,
    Return,
    Escape,
    Space,
    Backspace,
    Delete,
    Insert,
    Home,
    End,
    PageUp,
    PageDown,
    Left,
    Right,
    Up,
    Down,
    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    D0, D1, D2, D3, D4, D5, D6, D7, D8, D9,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
};

struct UiKeyEvent
{
    bool Down{true};
    EKey Key{EKey::None};
    EKeyModifier Modifiers{EKeyModifier::None};
    bool Repeat{false};
    uint64_t Sequence{};
};

// 文本输入(§5.7): Editing=false 提交 / true 组合中.
struct UiTextEvent
{
    bool Editing{false};
    std::string_view Text;   // 派发期有效, 留存即拷贝
    int32_t CursorStart{};
    int32_t CursorLength{};
};

// 拖拽生命周期(§5.3, 捕获者专属).
struct UiDragEvent
{
    Point StartWindow{};
    Point CurrentWindow{};
    uint64_t Sequence{};
};

// 文本输入处理器(§5.7): 聚焦控件实现后由路由层派发文本事件.
class ITextInputHandler
{
public:
    virtual ~ITextInputHandler() = default;
    virtual void handleTextEvent(UiTextEvent const& Event) = 0;
    // 编辑器声明吃掉 Tab(§5.4): 返回 true 时 Tab 不参与焦点导航.
    [[nodiscard]] virtual bool wantsKeyForText(UiKeyEvent const&) const { return false; }
};

} // namespace caelum::ui
