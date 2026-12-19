// Immediate.cpp — 立即模式 UI(ImGui 风格, 无控件树)。
// ============================================================================
//
// 布局即调用顺序: Begin/End 之间按序调用窗口与控件, 直接产出 UIDrawList
// (Changed 恒 true, 每帧重建缓冲)。控件交互语义:
//   Button  —— 点击 = 本帧按下(Lmb)且非持续按住(LmbHeld), 且鼠标在按钮上;
//   Slider  —— 按住(LmbHeld)或点击(Lmb)轨道即跳值, 更新后返回 true;
//   窗口    —— 标题条(24px)+ 内容区背景, 整体裁剪到窗口矩形; 控件裁剪到
//              内容区; 窗口外的控件不响应命中(与裁剪一致)。

#include <mirfak/ui/Immediate.hpp>

#include <algorithm>
#include <optional>

namespace pictor::mirfak::ui {

namespace {

    // 窗口几何常量(逻辑像素)
    constexpr float TitleBarHeight  = 24.0f;
    constexpr float CloseButtonSize = 20.0f;

    /** @brief 点是否落在矩形内(含边界)。 */
    [[nodiscard]] bool contains(Rect const& R, float X, float Y) noexcept
    {
        return X >= R.X && Y >= R.Y && X <= R.right() && Y <= R.bottom();
    }

    /** @brief 窗口内容区(标题条之下的区域)。 */
    [[nodiscard]] Rect contentRect(Rect const& Window) noexcept
    {
        float const H = Window.H > TitleBarHeight ? Window.H - TitleBarHeight : 0.0f;
        return Rect{Window.X, Window.Y + TitleBarHeight, Window.W, H};
    }

    /**
     * @brief 解析有效裁剪: 显式裁剪优先; 否则窗口内容区; 无窗口时全屏。
     */
    [[nodiscard]] std::optional<Rect> resolveClip(bool InWindow, Rect const& Window,
                                                  float LogicalW, float LogicalH,
                                                  std::optional<Rect> Explicit) noexcept
    {
        if (Explicit) {
            return Explicit;
        }
        if (InWindow) {
            return contentRect(Window);
        }
        return Rect{0.0f, 0.0f, LogicalW, LogicalH};
    }

    /** @brief 控件命中是否需要落在当前窗口内容区内。 */
    [[nodiscard]] bool hitTestable(bool InWindow, Rect const& Window, float X, float Y) noexcept
    {
        return !InWindow || contains(contentRect(Window), X, Y);
    }

} // namespace

void ImmediateContext::Begin(float LogicalWidthIn, float LogicalHeightIn, Input const& Input)
{
    List.Clear();       // 清空但保留容量(帧间复用, 稳态零分配)
    List.Changed = true; // 立即模式每帧重建缓冲(与保留模式复用路径互斥)
    In = Input;
    LogicalWidth  = LogicalWidthIn;
    LogicalHeight = LogicalHeightIn;
    CurrentWindow = {};
    InWindow      = false;
    WindowStack   = 0;
}

void ImmediateContext::End()
{
    // 预留: 帧末提交/同步点(文本图集上传、多面板合并等)
}

bool ImmediateContext::BeginWindow(std::string_view /*Title*/, Rect Bounds, bool* Open)
{
    ++WindowStack;
    InWindow      = true;
    CurrentWindow = Bounds;

    std::optional<Rect> const WindowClip = Bounds;
    // 标题条(高 24px)
    PushRect(List, Rect{Bounds.X, Bounds.Y, Bounds.W, TitleBarHeight},
             infra::LinearColor4D{0.15f, 0.18f, 0.24f, 0.95f}, WindowClip);
    // 内容区背景
    if (Bounds.H > TitleBarHeight) {
        PushRect(List, contentRect(Bounds),
                 infra::LinearColor4D{0.10f, 0.12f, 0.16f, 0.92f}, WindowClip);
    }

    // 关闭按钮区(标题条右端 20x20): 点击关闭并抑制本帧内容绘制
    bool CloseClicked = false;
    if (Open != nullptr) {
        Rect const Close{Bounds.X + Bounds.W - CloseButtonSize, Bounds.Y,
                         CloseButtonSize, CloseButtonSize};
        if (In.Lmb && !In.LmbHeld && contains(Close, In.MouseX, In.MouseY)) {
            *Open        = false;
            CloseClicked = true;
        }
    }
    return !CloseClicked;
}

void ImmediateContext::EndWindow()
{
    if (WindowStack > 0) {
        --WindowStack;
    }
    InWindow = WindowStack > 0;
}

void ImmediateContext::DrawRect(Rect R, infra::LinearColor4D Color, float CornerRadius,
                                std::optional<Rect> Clip)
{
    PushRect(List, R, Color,
             resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, Clip),
             CornerRadius);
}

bool ImmediateContext::Button(Rect R, infra::LinearColor4D Color, float CornerRadius)
{
    bool const Hovered = contains(R, In.MouseX, In.MouseY)
        && hitTestable(InWindow, CurrentWindow, In.MouseX, In.MouseY);
    bool const Pressed = Hovered && In.LmbHeld;

    infra::LinearColor4D StateColor = Color;
    if (Pressed) {
        StateColor = {0.2f, 0.24f, 0.32f, 1.0f};   // 按下
    } else if (Hovered) {
        StateColor = {0.3f, 0.36f, 0.47f, 1.0f};   // 悬停
    }
    drawFrame(R, StateColor, CornerRadius);

    // 点击 = 本帧按下且非持续按住, 且鼠标在按钮上
    return In.Lmb && !In.LmbHeld && Hovered;
}

bool ImmediateContext::Slider(Rect R, float* Value, float Min, float Max)
{
    if (Value == nullptr) {
        return false;
    }
    // Min/Max 乱序时按区间处理, 值恒 clamp 进 [min, max]
    float const Lo = std::min(Min, Max);
    float const Hi = std::max(Min, Max);
    *Value = std::clamp(*Value, Lo, Hi);

    bool const Hovered = contains(R, In.MouseX, In.MouseY)
        && hitTestable(InWindow, CurrentWindow, In.MouseX, In.MouseY);

    // 拖动(按住, 含按下帧)或点击轨道 → 直接跳值
    bool Updated = false;
    if (Hovered && (In.LmbHeld || In.Lmb)) {
        float const Fraction = R.W > 0.0f
            ? std::clamp((In.MouseX - R.X) / R.W, 0.0f, 1.0f)
            : 0.0f;
        *Value  = Lo + Fraction * (Hi - Lo);
        Updated = true;
    }

    float const FillFraction = (Hi - Lo > 0.0f) ? (*Value - Lo) / (Hi - Lo) : 0.0f;
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 轨道
    PushRect(List, R, infra::LinearColor4D{0.08f, 0.09f, 0.12f, 1.0f}, Clip, 2.0f);
    // 填充(按 (Value-Min)/(Max-Min))
    if (FillFraction > 0.0f) {
        PushRect(List, Rect{R.X, R.Y, R.W * FillFraction, R.H},
                 infra::LinearColor4D{0.2f, 0.8f, 0.4f, 1.0f}, Clip, 2.0f);
    }
    return Updated;
}

void ImmediateContext::ProgressBar(Rect R, float Fraction, infra::LinearColor4D Fill)
{
    float const F = std::clamp(Fraction, 0.0f, 1.0f);
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 底
    PushRect(List, R, infra::LinearColor4D{0.1f, 0.12f, 0.16f, 1.0f}, Clip, 2.0f);
    // 填充
    if (F > 0.0f) {
        PushRect(List, Rect{R.X, R.Y, R.W * F, R.H}, Fill, Clip, 2.0f);
    }
}

void ImmediateContext::SeparatorH(float Y, float Width, infra::LinearColor4D Color)
{
    float const X = InWindow ? CurrentWindow.X : 0.0f;
    PushRect(List, Rect{X, Y, Width, 1.0f}, Color,
             resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt));
}

void ImmediateContext::drawFrame(Rect R, infra::LinearColor4D Color, float Radius)
{
    std::optional<Rect> const Clip =
        resolveClip(InWindow, CurrentWindow, LogicalWidth, LogicalHeight, std::nullopt);

    // 背景矩形
    PushRect(List, R, Color, Clip, Radius);
    // 1px 边框(4 个 1px 细矩形)
    infra::LinearColor4D const Border{1.0f, 1.0f, 1.0f, 0.25f};
    PushRect(List, Rect{R.X, R.Y, R.W, 1.0f}, Border, Clip);
    PushRect(List, Rect{R.X, R.bottom() - 1.0f, R.W, 1.0f}, Border, Clip);
    PushRect(List, Rect{R.X, R.Y, 1.0f, R.H}, Border, Clip);
    PushRect(List, Rect{R.right() - 1.0f, R.Y, 1.0f, R.H}, Border, Clip);
}

} // namespace pictor::mirfak::ui
