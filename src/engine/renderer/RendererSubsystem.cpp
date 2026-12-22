//
// RendererSubsystem.cpp — 渲染子系统实现(渲染服务 + 帧输入翻译)
//

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderService.hpp>

DECLARE_LOG_CATEGORY(LogRender, "#26A69A");

namespace pictor {

RendererSubsystem::RendererSubsystem(infra::InfraDriver& InDriver)
    : Driver(InDriver) {
}

void RendererSubsystem::declare(DependencyBuilder& Deps) {
    Deps.inStage(EStage::Presentation);
    // 窗口/RHI 由 InfraDriver 在引擎之前就绪, 本子系统无前置依赖.
}

render::WindowMetrics RendererSubsystem::windowMetrics() const noexcept {
    render::WindowMetrics M;
    infra::WindowState const State =
        Driver.getApplication().getWindowManager().getState(Driver.getMainWindow());
    M.LogicalWidth  = static_cast<float>(State.Bounds.Width > 0 ? State.Bounds.Width : 1280);
    M.LogicalHeight = static_cast<float>(State.Bounds.Height > 0 ? State.Bounds.Height : 720);
    M.PixelWidth    = State.PixelWidth;
    M.PixelHeight   = State.PixelHeight;
    M.DpiScale      = State.DpiScale > 0.0f ? State.DpiScale : 1.0f;
    return M;
}

void RendererSubsystem::captureFrameInput(infra::FrameInputState const& Input) noexcept {
    FrameMouse.X        = Input.MouseX;
    FrameMouse.Y        = Input.MouseY;
    FrameMouse.Pressed  = Input.LeftPressed;
    FrameMouse.Released = Input.LeftReleased;
    FrameMouse.Held     = Input.LeftHeld;
}

std::expected<void, infra::TaskError> RendererSubsystem::onInitialize(infra::JobContext& /*Ctx*/) {
    // 窗口/交换链/RhiThread 已由 InfraDriver 就绪; 本节点只启动渲染服务.
    // 设备侧缓存(着色器/材质/网格/UI)+ 帧编排(RDG)由 mirfak 渲染服务提供.
    if (!pictor::rhi::RhiSystem::self().isInitialized()) {
        return std::unexpected(infra::makeScopeFailedError("RHI 未就绪(InfraDriver 必须先启动)"));
    }

    mirfak::RenderSettings Settings;
    Settings.MaxFramesInFlight = pictor::rhi::RhiSystem::self().framesInFlight();
    if (!mirfak::RenderService::self().initialize(Settings)) {
        return std::unexpected(infra::makeScopeFailedError("mirfak 渲染服务初始化失败"));
    }
    // W4: 渲染服务初始化完成(主线程)后启动独立渲染线程; 此后 RhiSystem 的
    // 帧接口只在渲染线程调用, 主线程仅投递帧包/resize。
    if (!mirfak::RenderService::self().startRenderThread()) {
        mirfak::RenderService::self().shutdown();
        return std::unexpected(infra::makeScopeFailedError("mirfak 渲染线程启动失败"));
    }
    LOG_INFO(LogRender, "渲染服务就绪(mirfak: RDG/材质/场景/UI; 独立渲染线程已启动)");
    return {};
}

void RendererSubsystem::onShutdown() noexcept {
    // W4 关闭顺序: 停渲染线程(哨兵 → join, 之后无新录制)→ 排空在途帧(槽位
    // fence)→ 渲染服务缓存释放; RHI 归 InfraDriver 所有, 由其逆序关闭 ——
    // 本节点不越权.
    mirfak::RenderService::self().stopRenderThread();
    if (pictor::rhi::RhiSystem::self().isInitialized()) {
        pictor::rhi::RhiSystem::self().waitForAllFrames();
    }
    mirfak::RenderService::self().shutdown();
}

} // namespace pictor
