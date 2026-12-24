//
// RendererSubsystem.cpp — 渲染子系统实现(渲染服务 + 帧输入翻译)
//

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderBackend.hpp>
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

    // UI 缩放必须严格等于 交换链像素 / 窗口逻辑尺寸: 布局与顶点以逻辑坐标
    // 生成, UIRenderer 以 FrameView.Logical* 做正交投影, 两者只有取同一比值
    // 才能 1:1 映射. 不能直接采用显示器的 content scale —— SDL3 在 Windows
    // 上窗口尺寸与像素尺寸相同(SDL_GetWindowSize 即物理像素), 而
    // SDL_GetWindowDisplayScale 返回显示器缩放(例如 180%), 若拿它当 UI DPI,
    // 渲染层会把 1280×720 的逻辑坐标按 711×400 投影, 整棵 UI 被放大 1.8 倍
    // 且被裁掉. macOS Retina 下 Bounds 为逻辑点、像素为其 2 倍, 比值即 2.0,
    // 高 DPI 语义保持不变. 这里以像素/逻辑比值为唯一真源.
    M.DpiScale = 1.0f;
    if (State.Bounds.Width > 0 && State.PixelWidth > 0) {
        M.DpiScale = static_cast<float>(State.PixelWidth) / static_cast<float>(State.Bounds.Width);
    } else if (State.DpiScale > 0.0f) {
        M.DpiScale = State.DpiScale;
    }
    return M;
}

void RendererSubsystem::captureFrameInput(infra::FrameInputState const& Input) noexcept {
    FrameMouse.X        = Input.MouseX;
    FrameMouse.Y        = Input.MouseY;
    FrameMouse.Pressed  = Input.LeftPressed;
    FrameMouse.Released = Input.LeftReleased;
    FrameMouse.Held     = Input.LeftHeld;
    // 评审新增 2026-12-24(相机控制): 右键/相对位移/键位掩码透传 gameplay。
    FrameMouse.RightPressed = Input.RightPressed;
    FrameMouse.RightHeld    = Input.RightHeld;
    FrameMouse.RelX         = Input.MouseRelX;
    FrameMouse.RelY         = Input.MouseRelY;
    FrameMouse.HeldKeys     = Input.HeldKeys;
}

std::span<infra::PlatformEvent const> RendererSubsystem::frameEvents() const noexcept {
    return Driver.frameEvents();
}

infra::IWindowManager& RendererSubsystem::windowManager() noexcept {
    return Driver.getApplication().getWindowManager();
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

bool RendererSubsystem::isDeviceLost() const noexcept {
    auto& Service = mirfak::RenderService::self();
    return Service.isInitialized()
        && Service.lastFrameStatus() == mirfak::EFrameStatus::DeviceLost;
}

std::expected<void, infra::TaskError> RendererSubsystem::tryRecoverDevice() {
    using infra::EBackendKind;
    using infra::NativeWindowHandle;

    auto& Service = mirfak::RenderService::self();
    auto& System  = pictor::rhi::RhiSystem::self();

    // 1) 停渲染线程 + 排空在途帧(设备已丢失, fence 等待失败忽略)。
    Service.stopRenderThread();
    if (System.isInitialized()) {
        System.waitForAllFrames();
    }

    // 2) 设备失效: 先清空 GPU 侧缓存(全仓 invalidateDeviceResources 调用点;
    //    渲染线程已 join, 调用安全), 再释放渲染服务缓存与丢失的 RHI 设备。
    if (Service.isInitialized()) {
        Service.invalidateDeviceResources();
    }
    Service.shutdown();
    uint32_t const FramesInFlight = System.framesInFlight();   // 保留原槽位数
    System.shutdown();

    // 3) 重建 RHI(与 InfraDriver::bootRhi 同路径: 原生句柄/像素尺寸重取)。
    auto& WindowManager = Driver.getApplication().getWindowManager();
    NativeWindowHandle const Native = WindowManager.getNativeHandle(Driver.getMainWindow());
    if (Native.Backend == EBackendKind::Null || !Native.Handle) {
        return std::unexpected(infra::makeScopeFailedError("设备恢复失败: 原生窗口句柄不可用"));
    }
    infra::WindowState const State = WindowManager.getState(Driver.getMainWindow());
    uint32_t const Width  = State.PixelWidth > 0 ? State.PixelWidth : 1280;
    uint32_t const Height = State.PixelHeight > 0 ? State.PixelHeight : 720;
    if (!System.initialize(Native.Handle, Width, Height, FramesInFlight)) {
        return std::unexpected(infra::makeScopeFailedError("设备恢复失败: RHI 重建失败"));
    }

    // 4) 重建渲染服务并重启渲染线程。
    mirfak::RenderSettings Settings;
    Settings.MaxFramesInFlight = System.framesInFlight();
    if (!Service.initialize(Settings)) {
        System.shutdown();
        return std::unexpected(infra::makeScopeFailedError("设备恢复失败: 渲染服务重建失败"));
    }
    if (!Service.startRenderThread()) {
        Service.shutdown();
        System.shutdown();
        return std::unexpected(infra::makeScopeFailedError("设备恢复失败: 渲染线程重启失败"));
    }
    LOG_INFO(LogRender, "设备丢失恢复完成(RHI {}x{} 重建, 渲染线程已重启)", Width, Height);
    return {};
}

} // namespace pictor
