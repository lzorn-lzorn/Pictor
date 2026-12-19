// UiTypes.hpp — UI 公共枚举与基础类型(可见性/状态位/失效位/对齐/约束).
//
// 标注: EInvalidationReason 语义与参考实现一致并补 Style 位;
// EVisibility 在参考(Visible/Hidden)基础上补 Collapsed(设计文档 §2.1 三态).

#pragma once

#include <caelum/Color.hpp>
#include <caelum/Math.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>

namespace caelum::ui {

using Color = caelum::Color;
using Vec2f = caelum::Vec2f;
using Point = caelum::Point;
using Size = caelum::Size;
using Rect = caelum::Rect;
using Transform = caelum::Transform;
using EdgeInsets = caelum::EdgeInsets;

using Padding = EdgeInsets;   // 内边距
using Margin = EdgeInsets;    // 外边距

// 控件树深度上限(悬空防护缓冲/悬停链/序列化硬上限共用, §7.6).
inline constexpr std::size_t kMaxUiDepth = 64;

// ---- 可见性(驱动布局与命中) ----
enum class EVisibility : std::uint8_t
{
    Visible,     // 参与布局 + 绘制 + 命中
    Hidden,      // 占位布局, 不绘制不命中
    Collapsed,   // 不参与布局(父重新排布), 不绘制不命中
};

// ---- 控件状态位(路由层/焦点管理器唯一维护, §2.1; 驱动样式伪类 §8.1) ----
enum class EWidgetState : std::uint16_t
{
    None = 0,
    Hovered = 1u << 0,
    Pressed = 1u << 1,
    Focused = 1u << 2,
    Disabled = 1u << 3,   // 自身或祖先 disabled(继承)
    Selected = 1u << 4,
    Checked = 1u << 5,
};

[[nodiscard]] constexpr EWidgetState operator|(EWidgetState L, EWidgetState R) noexcept
{
    return static_cast<EWidgetState>(static_cast<std::uint16_t>(L) | static_cast<std::uint16_t>(R));
}
[[nodiscard]] constexpr EWidgetState operator&(EWidgetState L, EWidgetState R) noexcept
{
    return static_cast<EWidgetState>(static_cast<std::uint16_t>(L) & static_cast<std::uint16_t>(R));
}
[[nodiscard]] constexpr bool HasState(EWidgetState Value, EWidgetState Test) noexcept
{
    return (static_cast<std::uint16_t>(Value) & static_cast<std::uint16_t>(Test)) != 0;
}

// ---- 失效原因(位标记, §3.3; 语义参照参考实现并补 Style) ----
enum class EInvalidationReason : std::uint32_t
{
    None = 0,
    IVisual = 1u << 0,    // 尺寸/位置重算(measure + arrange), 隐含 Paint
    Paint = 1u << 1,      // 绘制内容重新生成
    Visibility = 1u << 2, // 隐含 Paint 与 HitTest
    ChildOrder = 1u << 3, // 子顺序/Z 序变化, 隐含 Paint 与 HitTest
    HitTest = 1u << 4,    // 命中相关状态变化(如 AcceptEvents)
    Clipping = 1u << 5,   // 裁剪相关状态变化(如 EnableOuterRender), 隐含 Paint
    Style = 1u << 6,      // 样式属性变化(被细化为 Paint/IVisual, §8.2)
    All = IVisual | Paint | Visibility | ChildOrder | HitTest | Clipping | Style,
};

[[nodiscard]] constexpr EInvalidationReason operator|(EInvalidationReason L, EInvalidationReason R) noexcept
{
    return static_cast<EInvalidationReason>(static_cast<std::uint32_t>(L) | static_cast<std::uint32_t>(R));
}
[[nodiscard]] constexpr EInvalidationReason operator&(EInvalidationReason L, EInvalidationReason R) noexcept
{
    return static_cast<EInvalidationReason>(static_cast<std::uint32_t>(L) & static_cast<std::uint32_t>(R));
}
constexpr EInvalidationReason& operator|=(EInvalidationReason& L, EInvalidationReason R) noexcept
{
    L = L | R;
    return L;
}
[[nodiscard]] constexpr EInvalidationReason operator~(EInvalidationReason Value) noexcept
{
    return static_cast<EInvalidationReason>(~static_cast<std::uint32_t>(Value)
        & static_cast<std::uint32_t>(EInvalidationReason::All));
}

[[nodiscard]] constexpr bool HasInvalidation(EInvalidationReason Reasons, EInvalidationReason Test) noexcept
{
    return (static_cast<std::uint32_t>(Reasons) & static_cast<std::uint32_t>(Test)) != 0;
}

// 会改变绘制列表内容的原因集合(HitTest 不影响顶点, 不在其中, 与参考一致).
inline constexpr EInvalidationReason PaintInvalidationReasons =
    EInvalidationReason::Paint | EInvalidationReason::Visibility |
    EInvalidationReason::ChildOrder | EInvalidationReason::Clipping |
    EInvalidationReason::Style;

// 归一化: 补齐隐含从属原因(参考实现 + Style).
[[nodiscard]] constexpr EInvalidationReason NormalizeInvalidation(EInvalidationReason Reason) noexcept
{
    if (HasInvalidation(Reason, EInvalidationReason::IVisual))
    {
        Reason |= EInvalidationReason::Paint;
    }
    if (HasInvalidation(Reason, EInvalidationReason::Visibility))
    {
        Reason |= EInvalidationReason::Paint | EInvalidationReason::HitTest;
    }
    if (HasInvalidation(Reason, EInvalidationReason::ChildOrder))
    {
        Reason |= EInvalidationReason::Paint | EInvalidationReason::HitTest;
    }
    if (HasInvalidation(Reason, EInvalidationReason::Clipping))
    {
        Reason |= EInvalidationReason::Paint;
    }
    return Reason;
}

// 一帧内因失效实际做了哪些工作(保留模式下可能什么都没做, 参考实现原样).
struct UIUpdateReport
{
    bool DidLayout{};
    bool DidPaint{};
    EInvalidationReason Reasons{EInvalidationReason::None};
};

// ---- 对齐 ----
enum class EAlignment : std::uint8_t
{
    Start,
    Center,
    End,
    Fill,
};

// ---- Flex 布局枚举(§3.2b) ----
// 主轴方向: Row 主轴沿 X, Column 主轴沿 Y; Reverse 反转.
enum class EFlexDirection : std::uint8_t
{
    Row,
    RowReverse,
    Column,
    ColumnReverse,
};

// 主轴对齐(justify-content): 剩余空间在主轴上的分配方式.
enum class EMainAxisAlignment : std::uint8_t
{
    Start,
    Center,
    End,
    SpaceBetween,
    SpaceAround,
    SpaceEvenly,
};

// 交叉轴对齐(align-items).
enum class ECrossAxisAlignment : std::uint8_t
{
    Start,
    Center,
    End,
    Stretch,
};

// 主轴空间不足时的处理策略.
enum class EFlexOverflow : std::uint8_t
{
    Clip,
    Shrink,
};

// ---- 测量约束(§3.1): min/max 承载窗口缩放与换行约束; 期望尺寸按(约束+版本)缓存 ----
struct MeasureConstraints
{
    float MinW{0}, MaxW{std::numeric_limits<float>::infinity()};
    float MinH{0}, MaxH{std::numeric_limits<float>::infinity()};

    friend constexpr bool operator==(MeasureConstraints const&, MeasureConstraints const&) noexcept = default;
};

// 无边约束(容器自然尺寸测量).
inline constexpr MeasureConstraints kUnconstrained{};

// ---- 光标形状(引擎侧消费, §6.3) ----
enum class ECursorShape : std::uint8_t
{
    Arrow,
    IBeam,
    Hand,
    ResizeX,
    ResizeY,
    Move,
    Wait,
    NotAllowed,
};

} // namespace caelum::ui
