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

#include <mirfak/ui/UI.hpp>

namespace pictor::mirfak::ui {

class PICTOR_CORE_API ImmediateContext
{
public:
    /** @brief 注入的输入状态(逻辑坐标, Y 向下)。 */
    struct Input
    {
        float MouseX{0}, MouseY{0};
        bool LeftPressed{false};   // 本帧按下(点击边沿)
        bool LeftHeld{false};      // 按住(拖拽)
    };

    ImmediateContext() = default;

    /** @brief 帧初: 重置列表与输入。 */
    void begin(float FrameWidth, float FrameHeight, Input const& InputState);
    void end();

    /** @brief 产出绘制列表(end 后读取)。 */
    [[nodiscard]] UIDrawList& drawList() noexcept { return List; }
    [[nodiscard]] UIDrawList const& drawList() const noexcept { return List; }

    // ---- 窗口 ----
    /** @brief 开始窗口(标题条 24px + 内容区); Open 可为空(不可关闭)。 */
    bool beginWindow(std::string_view Title, Rect Bounds, bool* Open = nullptr);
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
    uint32_t WindowStack{0};
};

} // namespace pictor::mirfak::ui
