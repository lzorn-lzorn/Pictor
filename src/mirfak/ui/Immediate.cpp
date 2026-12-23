// Immediate.cpp — 立即模式 UI(ImGui 风格, 无控件树)。
// ============================================================================
//
// 布局即调用顺序: Begin/End 之间按序调用窗口与控件, 直接产出 UIDrawList
// (Changed 恒 true, 每帧重建缓冲)。控件交互语义:
//   button  —— 点击 = 本帧按下边沿(LeftPressed)且鼠标在按钮上(不依赖
//             !LeftHeld 的未定义契约, 见 Immediate.hpp Input 契约);
//   slider  —— 按住(LeftHeld, 拖拽)或按下边沿(LeftPressed)轨道即跳值,
//             更新后返回 true; 非有限输入先归零钳制;
//   窗口    —— 标题条(24px)+ 内容区背景, 整体裁剪到窗口矩形; 控件裁剪到
//              内容区; 窗口外的控件不响应命中(与裁剪一致)。窗口为矩形栈:
//              beginWindow 入栈 / endWindow 出栈, 嵌套时恢复外层上下文;
//              beginWindow 返回 false(关闭点击)时内部自平衡, 调用方按契约
//              跳过内容与 endWindow。

#include <mirfak/ui/Immediate.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace pictor::mirfak::ui {

namespace {

    // 窗口几何常量(逻辑像素)
    constexpr float TitleBarHeight  = 24.0f;
    constexpr float CloseButtonSize = 20.0f;

    /** @brief 点是否落在矩形内(含边界)。 */
    [[nodiscard]] bool contains(Rect const& Bounds, float X, float Y) noexcept
    {
        return X >= Bounds.X && Y >= Bounds.Y && X <= Bounds.right() && Y <= Bounds.bottom();
    }

    /** @brief 窗口内容区(标题条之下的区域)。 */
    [[nodiscard]] Rect contentRect(Rect const& Window) noexcept
    {
        float const ContentHeight = Window.Height > TitleBarHeight ? Window.Height - TitleBarHeight : 0.0f;
        return Rect{Window.X, Window.Y + TitleBarHeight, Window.Width, ContentHeight};
    }

    /**
     * @brief 解析有效裁剪: 显式裁剪优先; 否则窗口内容区; 无窗口时全屏。
     */
    [[nodiscard]] std::optional<Rect> resolveClip(bool InWindow, Rect const& Window,
                                                  float LogicalWidth, float LogicalHeight,
                                                  std::optional<Rect> Explicit) noexcept
    {
        if (Explicit) {
            return Explicit;
        }
        if (InWindow) {
            return contentRect(Window);
        }
        return Rect{0.0f, 0.0f, LogicalWidth, LogicalHeight};
    }

    /** @brief 控件命中是否需要落在当前窗口内容区内。 */
    [[nodiscard]] bool hitTestable(bool InWindow, Rect const& Window, float MouseX, float MouseY) noexcept
    {
        return !InWindow || contains(contentRect(Window), MouseX, MouseY);
    }

} // namespace

void ImmediateContext::begin(float FrameWidth, float FrameHeight, Input const& InputState)
{
    List.clear();       // 清空但保留容量(帧间复用, 稳态零分配)
    List.Changed = true; // 立即模式每帧重建缓冲(与保留模式复用路径互斥)
    FrameInput = InputState;
    LogicalWidth  = FrameWidth;
    LogicalHeight = FrameHeight;
    CurrentWindow = {};
    InWindow      = false;
    WindowStack.clear();
}

void ImmediateContext::end()
{
    // 预留: 帧末提交/同步点(文本图集上传、多面板合并等)
}

bool ImmediateContext::beginWindow(std::string_view /*Title*/, Rect Bounds, bool* Open)
{
    // 窗口矩形入栈: 嵌套窗口出栈时按栈恢复外层上下文(修复: 此前仅计数,
    // 嵌套后恢复的 CurrentWindow 是内层矩形, 外层控件裁剪错位)。
    WindowStack.push_back(Bounds);
    InWindow      = true;
    CurrentWindow = Bounds;

    std::optional<Rect> const WindowClip = Bounds;
    // 标题条(高 24px)
    pushRect(List, Rect{Bounds.X, Bounds.Y, Bounds.Width, TitleBarHeight},
             infra::LinearColor4D{0.15f, 0.18f, 0.24f, 0.95f}, WindowClip);
    // 内容区背景
    if (Bounds.Height > TitleBarHeight) {
        pushRect(List, contentRect(Bounds),
                 infra::LinearColor4D{0.10f, 0.12f, 0.16f, 0.92f}, WindowClip);
    }

    // 关闭按钮区(标题条右端 20x20): 点击关闭并抑制本帧内容绘制。
    // 点击 = 按下边沿且位于关闭按钮上(不依赖 !LeftHeld)。
    bool CloseClicked = false;
    if (Open != nullptr) {
        Rect const Close{Bounds.X + Bounds.Width - CloseButtonSize, Bounds.Y,
                         CloseButtonSize, CloseButtonSize};
        if (FrameInput.LeftPressed && contains(Close, FrameInput.MouseX, FrameInput.MouseY)) {
            *Open        = false;
            CloseClicked = true;
            // 自平衡: 调用方按契约跳过本窗口内容与 endWindow —— 这里直接
            // 出栈并恢复外层上下文, 不污染后续控件状态。
            WindowStack.pop_back();
            InWindow = !WindowStack.empty();
            if (InWindow) {
                CurrentWindow = WindowStack.back();
            }
        }
    }
    return !CloseClicked;
}

void ImmediateContext::endWindow()
{
    // 与 beginWindow 的入栈配对; beginWindow 返回 false(关闭)时已自平衡,
    // 调用方按契约跳过 endWindow —— 此处空栈防御性 no-op。
    if (!WindowStack.empty()) {
        WindowStack.pop_back();
    }
    InWindow = !WindowStack.empty();
    if (InWindow) {
        CurrentWindow = WindowStack.back();
    }
}

void ImmediateContext::drawRect(Rect Bounds, infra::LinearColor4D Color, float CornerRadius,
                                std::optional<Rect> Clip)
{
    pushRect(List, Bounds, Color,
             resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, Clip),
             CornerRadius);
}

bool ImmediateContext::button(Rect Bounds, infra::LinearColor4D Color, float CornerRadius)
{
    bool const Hovered = contains(Bounds, FrameInput.MouseX, FrameInput.MouseY)
        && hitTestable(InWindow, CurrentWindow, FrameInput.MouseX, FrameInput.MouseY);
    bool const Pressed = Hovered && FrameInput.LeftHeld;

    infra::LinearColor4D StateColor = Color;
    if (Pressed) {
        StateColor = {0.2f, 0.24f, 0.32f, 1.0f};   // 按下
    } else if (Hovered) {
        StateColor = {0.3f, 0.36f, 0.47f, 1.0f};   // 悬停
    }
    drawFrame(Bounds, StateColor, CornerRadius);

    // 点击 = 本帧按下边沿且鼠标在按钮上(不依赖 !LeftHeld 的未定义契约)
    return FrameInput.LeftPressed && Hovered;
}

bool ImmediateContext::slider(Rect Bounds, float* Value, float Min, float Max)
{
    if (Value == nullptr) {
        return false;
    }
    // 评审修复: inf/NaN 输入会污染 clamp 与比例运算(0*inf = NaN 等)——
    // 先归零, 再由下方 clamp 落入 [Min,Max]。
    if (!std::isfinite(*Value)) {
        *Value = 0.0f;
    }
    // Min/Max 乱序时按区间处理, 值恒 clamp 进 [min, max]
    float const MinValue = std::min(Min, Max);
    float const MaxValue = std::max(Min, Max);
    *Value = std::clamp(*Value, MinValue, MaxValue);

    bool const Hovered = contains(Bounds, FrameInput.MouseX, FrameInput.MouseY)
        && hitTestable(InWindow, CurrentWindow, FrameInput.MouseX, FrameInput.MouseY);

    // 拖动(按住, 含按下帧)或点击轨道 → 直接跳值
    bool Updated = false;
    if (Hovered && (FrameInput.LeftHeld || FrameInput.LeftPressed)) {
        float const Fraction = Bounds.Width > 0.0f
            ? std::clamp((FrameInput.MouseX - Bounds.X) / Bounds.Width, 0.0f, 1.0f)
            : 0.0f;
        *Value  = MinValue + Fraction * (MaxValue - MinValue);
        Updated = true;
    }

    float const FillFraction = (MaxValue - MinValue > 0.0f) ? (*Value - MinValue) / (MaxValue - MinValue) : 0.0f;
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 轨道
    pushRect(List, Bounds, infra::LinearColor4D{0.08f, 0.09f, 0.12f, 1.0f}, Clip, 2.0f);
    // 填充(按 (Value-Min)/(Max-Min))
    if (FillFraction > 0.0f) {
        pushRect(List, Rect{Bounds.X, Bounds.Y, Bounds.Width * FillFraction, Bounds.Height},
                 infra::LinearColor4D{0.2f, 0.8f, 0.4f, 1.0f}, Clip, 2.0f);
    }
    return Updated;
}

void ImmediateContext::progressBar(Rect Bounds, float Fraction, infra::LinearColor4D Fill)
{
    float const ClampedFraction = std::clamp(Fraction, 0.0f, 1.0f);
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 底
    pushRect(List, Bounds, infra::LinearColor4D{0.1f, 0.12f, 0.16f, 1.0f}, Clip, 2.0f);
    // 填充
    if (ClampedFraction > 0.0f) {
        pushRect(List, Rect{Bounds.X, Bounds.Y, Bounds.Width * ClampedFraction, Bounds.Height}, Fill, Clip, 2.0f);
    }
}

void ImmediateContext::separatorH(float PositionY, float Width, infra::LinearColor4D Color)
{
    float const StartX = InWindow ? CurrentWindow.X : 0.0f;
    pushRect(List, Rect{StartX, PositionY, Width, 1.0f}, Color,
             resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt));
}

void ImmediateContext::drawFrame(Rect Bounds, infra::LinearColor4D Color, float Radius)
{
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 背景矩形
    pushRect(List, Bounds, Color, Clip, Radius);
    // 1px 边框(4 个 1px 细矩形)
    infra::LinearColor4D const Border{1.0f, 1.0f, 1.0f, 0.25f};
    pushRect(List, Rect{Bounds.X, Bounds.Y, Bounds.Width, 1.0f}, Border, Clip);
    pushRect(List, Rect{Bounds.X, Bounds.bottom() - 1.0f, Bounds.Width, 1.0f}, Border, Clip);
    pushRect(List, Rect{Bounds.X, Bounds.Y, 1.0f, Bounds.Height}, Border, Clip);
    pushRect(List, Rect{Bounds.right() - 1.0f, Bounds.Y, 1.0f, Bounds.Height}, Border, Clip);
}

} // namespace pictor::mirfak::ui
