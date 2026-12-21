//
// RenderModule.cpp — 渲染子模块实现
//

#include <engine/module/RenderModule.hpp>

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderService.hpp>

#include <memory>

namespace pictor {

RenderModule::RenderModule(infra::InfraDriver& InDriver)
    : Driver(InDriver) {
}

void RenderModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<RendererSubsystem>(Driver);
    Subsystem = Sub.get();               // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> RenderModule::tick(float DeltaSeconds) {
    (void)DeltaSeconds;

    // ① 底座事件泵 + 帧输入快照(每帧一次; ui/game 同帧只读)
    infra::FrameInputState const& Input = Driver.pollFrameInput();
    if (Input.QuitRequested) {
        return std::unexpected(infra::makeQuitRequestedError("用户请求关闭窗口"));
    }
    Subsystem->captureFrameInput(Input);

    // UI 逻辑尺寸(窗口逻辑点)注入渲染服务: 投影按逻辑点, 视口/裁剪按像素,
    // 高 DPI 下由 UIRenderer 按 像素/逻辑 比例换算.
    {
        render::WindowMetrics const Metrics = Subsystem->windowMetrics();
        mirfak::RenderService::self().setUiLogicalSize(
            static_cast<uint32_t>(Metrics.LogicalWidth),
            static_cast<uint32_t>(Metrics.LogicalHeight));
    }

    // ② 窗口像素尺寸变化 -> 交换链重建(RhiThread 内执行)
    if (Input.HasResize) {
        pictor::rhi::RhiSystem::self().onResize(Input.ResizeWidth, Input.ResizeHeight);
    }
    return {};
}

} // namespace pictor
