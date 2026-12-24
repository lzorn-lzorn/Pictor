#pragma once
// ============================================================================
// RendererSubsystem.hpp — 渲染子系统实现(RenderModule 的载荷)
// ============================================================================
//
// 重构后职责: 窗口 / 事件 / RHI 由 InfraDriver 提供(见
// infra/launcher/driver/InfraDriver.hpp, 引擎启动前即已就绪), 本子系统只负责:
//   * mirfak 渲染服务(RDG/材质/场景/UI)的启动与逆拓扑关闭 —— W4 起含独立
//     渲染线程(initialize 后 startRenderThread; 关闭先 stopRenderThread
//     再排空在途帧与缓存);
//   * 把底座的帧输入快照(infra::FrameInputState)翻译为引擎帧输入
//     (MouseState), ui / game 模块同帧只读, 保证边沿一致可见.
//
// 帧输入快照约定: RenderModule::tick 每帧采集一次(消费底座边沿), ui/game
// 同帧只读快照, 边沿对两个消费者一致可见.

#include <cstdint>
#include <expected>
#include <span>

#include <infra/launcher/driver/InfraDriver.hpp>
#include <infra/platform/IWindowManager.hpp>
#include <infra/task/TaskError.hpp>

#include <engine/initializer/EngineSubsystem.hpp>

namespace pictor::render {

/** @brief 一帧的指针(鼠标)输入快照; 坐标为窗口本地逻辑点。 */
/** @brief 帧鼠标/键位快照(渲染模块每帧采集; gameplay 经 GameInput 消费)。 */
struct MouseState {
    float X{0};
    float Y{0};
    bool  Pressed{false};   // 本帧左键按下(边沿; 采集后清除)
    bool  Released{false};  // 本帧左键释放(边沿; 采集后清除)
    bool  Held{false};      // 左键按住(拖拽)
    // 评审新增 2026-12-24(相机控制): 右键 + 相对位移 + 按住的键位掩码
    // (infra::FrameInputState 透传; EKey 词汇见 PlatformTypes.hpp)。
    bool  RightPressed{false};
    bool  RightHeld{false};
    float RelX{0};          // 本帧累计相对位移(逻辑点)
    float RelY{0};
    infra::KeyMask HeldKeys{};
};

/** @brief 窗口度量(逻辑点尺寸 / 物理像素尺寸 / 有效 UI 缩放; 主线程读). */
struct WindowMetrics {
    float    LogicalWidth{0};
    float    LogicalHeight{0};
    uint32_t PixelWidth{0};
    uint32_t PixelHeight{0};
    // UI 逻辑点 → 像素的有效缩放 = PixelWidth / LogicalWidth(不是显示器
    // content scale; 保证布局、正交投影与鼠标坐标使用同一坐标系).
    float    DpiScale{1.0f};
};

} // namespace pictor::render

namespace pictor {

// 渲染子系统: mirfak 渲染服务 + 帧输入翻译(窗口/RHI 由底座提供).
class RendererSubsystem final : public IEngineSubsystem {
public:
    explicit RendererSubsystem(infra::InfraDriver& InDriver);

    std::string_view name() const noexcept override { return "renderer"; }

    // 渲染服务创建/销毁必须在主线程(与窗口/RHI 同线程)
    infra::ENamedThread affinity() const noexcept override { return infra::ENamedThread::Main; }

    void declare(DependencyBuilder& Deps) override;

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& Ctx) override;

    void onShutdown() noexcept override;

    /**
     * @brief 采集本帧输入快照(RenderModule::tick 每帧调用一次; 消费边沿)
     */
    void captureFrameInput(infra::FrameInputState const& Input) noexcept;

    /**
     * @brief 本帧输入快照(同帧只读; 见文件头约定)
     */
    [[nodiscard]] render::MouseState const& frameMouse() const noexcept { return FrameMouse; }

    /**
     * @brief 本帧平台事件视图(InfraDriver::pollFrameInput 已泵取; 供 UI 层
     *        翻译键盘/文本/拖放等未进快照的事件; 下次 poll 前有效).
     */
    [[nodiscard]] std::span<infra::PlatformEvent const> frameEvents() const noexcept;

    /**
     * @brief 平台窗口管理器(GenericWindow 对象注册表; 上层绑定主窗口用).
     */
    [[nodiscard]] infra::IWindowManager& windowManager() noexcept;

    /**
     * @brief 主窗口句柄.
     */
    [[nodiscard]] infra::WindowRef mainWindow() const noexcept { return Driver.getMainWindow(); }

    /**
     * @brief 当前窗口度量(逻辑尺寸/像素尺寸/缩放; 每帧实时查询平台状态).
     * UI 以逻辑点布局, 渲染层按 DpiScale 换算像素(§3.5).
     */
    [[nodiscard]] render::WindowMetrics windowMetrics() const noexcept;

    /**
     * @brief 渲染服务最近帧状态为 DeviceLost(设备丢失, 需整体重建)。
     */
    [[nodiscard]] bool isDeviceLost() const noexcept;

    /**
     * @brief 设备丢失重建闭环(P1-4): 停渲染线程 → 排空在途帧 → 清 GPU 侧
     *        缓存(invalidateDeviceResources 调用点)→ 释放渲染服务 → 关闭并
     *        重建 RhiSystem(窗口句柄/当前像素尺寸从平台层重取, 与
     *        InfraDriver::bootRhi 同路径)→ 重建渲染服务并重启渲染线程。
     * @return 全链路成功; 任一步失败保持关闭态(下一帧可重试)。
     */
    std::expected<void, infra::TaskError> tryRecoverDevice();

private:
    infra::InfraDriver& Driver;
    render::MouseState FrameMouse;
};

} // namespace pictor
