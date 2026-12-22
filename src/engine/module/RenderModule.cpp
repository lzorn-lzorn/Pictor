//
// RenderModule.cpp — 渲染子模块实现
//

#include <engine/module/RenderModule.hpp>

#include <engine/renderer/RendererSubsystem.hpp>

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

    // ② 窗口像素尺寸变化 -> 投递渲染线程(W4: 帧首消费并重建交换链,
    //    重建在 RhiThread 内执行; 主线程不再直调 RhiSystem)。
    if (Input.HasResize) {
        pictor::mirfak::RenderService::self().enqueueResize(Input.ResizeWidth, Input.ResizeHeight);
    }
    return {};
}

void RenderModule::onPreShutdown() noexcept {
    // W4: 在子系统逆拓扑关闭之前停渲染线程(哨兵 → join)。关闭顺序约束:
    // ui 子系统先于 renderer 关闭, 其纹理注销(UIRenderer::unregisterTexture)
    // 会触碰渲染线程独占的 UI 渲染器 —— 必须先 join 渲染线程, 消除最后一帧
    // 录制与纹理拆除的竞态。RendererSubsystem::onShutdown 的 stopRenderThread
    // 幂等兜底, 此处提前执行即覆盖全程。
    pictor::mirfak::RenderService::self().stopRenderThread();
}

} // namespace pictor
