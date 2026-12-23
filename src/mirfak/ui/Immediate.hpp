#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// Immediate.hpp — 立即模式 UI(ImGui 风格, 无控件树)
// ============================================================================
//
// 立即模式 = 布局即调用顺序: 每帧 begin/end 之间按序调用窗口与控件函数,
// 直接产出 UIDrawList(Changed 恒 true, 每帧重建缓冲)。
// 与保留模式(caelum 适配层)共享同一消费端(UIRenderer / UI Pass)。
//
// v1 控件: 窗口(标题条 + 可拖动)、矩形面板、按钮、滑条、进度条、分隔线。
// 文本渲染依赖字体图集(里程碑: caelum 字体服务注入), 控件暂以色块表意。

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <mirfak/ui/UI.hpp>

namespace pictor::mirfak::ui {

class PICTOR_CORE_API ImmediateContext
{
public:
    /** @brief 注入的输入状态(逻辑坐标, Y 向下)。 */
    struct Input
    {
        float MouseX{0}, MouseY{0};
        // 契约(与 render::MouseState 对应, 见 RendererSubsystem.hpp):
        //   LeftPressed = 本帧按下边沿(采集后清除; 与 LeftHeld 互斥),
        //   LeftHeld    = 按住状态(拖拽)。
        // 点击判定只依赖 LeftPressed + 命中(button/关闭按钮), 不再依赖
        // "LeftPressed && !LeftHeld" 的未定义契约。
        bool LeftPressed{false};
        bool LeftHeld{false};
    };

    ImmediateContext() = default;

    /** @brief 帧初: 重置列表、输入与窗口栈。 */
    void begin(float FrameWidth, float FrameHeight, Input const& InputState);
    void end();

    /** @brief 产出绘制列表(end 后读取)。 */
    [[nodiscard]] UIDrawList& drawList() noexcept { return List; }
    [[nodiscard]] UIDrawList const& drawList() const noexcept { return List; }

    // ---- 窗口 ----
    /**
     * @brief 开始窗口(标题条 24px + 内容区; 窗口矩形入栈); Open 可为空
     *        (不可关闭)。
     * @return false = 本帧关闭被点击: 内部已自平衡(本窗口出栈并恢复外层
     *         上下文), 调用方必须跳过本窗口的内容绘制与 endWindow ——
     *         跳过 endWindow 不会污染后续状态。误调 endWindow 属调用方
     *         契约错误(会多弹一层外层窗口), 仅空栈时为防御性 no-op。
     */
    bool beginWindow(std::string_view Title, Rect Bounds, bool* Open = nullptr);
    /** @brief 结束窗口(窗口矩形出栈, 恢复外层窗口上下文; 空栈防御性 no-op)。 */
    void endWindow();

    // ---- 控件(在窗口内调用; 也支持裸画布) ----
    void drawRect(Rect Bounds, infra::LinearColor4D Color, float CornerRadius = 0,
              std::optional<Rect> Clip = std::nullopt);
    /** @brief 按钮: 返回本帧被点击(按下且位于其上)。 */
    bool button(Rect Bounds, infra::LinearColor4D Color = {0.25f, 0.3f, 0.4f, 1.0f},
                float CornerRadius = 4.0f);
    /** @brief 滑条: 返回拖动中(值已更新)。 */
    bool slider(Rect Bounds, float* Value, float Min, float Max);
    void progressBar(Rect Bounds, float Fraction, infra::LinearColor4D Fill = {0.2f, 0.8f, 0.4f, 1.0f});
    void separatorH(float PositionY, float Width, infra::LinearColor4D Color = {1.0f, 1.0f, 1.0f, 0.15f});

private:
    void drawFrame(Rect Bounds, infra::LinearColor4D Color, float Radius = 4.0f);

    UIDrawList List;
    Input FrameInput{};
    float LogicalWidth{0}, LogicalHeight{0};
    Rect CurrentWindow{};
    bool InWindow{false};
    // 评审修复: 窗口矩形栈(push 于 beginWindow, pop 于 endWindow)取代计数 ——
    // 嵌套窗口出栈时恢复外层窗口矩形, InWindow 语义随栈空判定。
    std::vector<Rect> WindowStack;
};

} // namespace pictor::mirfak::ui
