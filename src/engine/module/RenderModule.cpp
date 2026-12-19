//
// RenderModule.cpp — 渲染子模块实现
//

#include <engine/module/RenderModule.hpp>

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/rhi/RhiSystem.hpp>

#include <memory>

namespace pictor {

RenderModule::RenderModule(EngineConfig const& InConfig)
    : Config(InConfig) {
}

void RenderModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<RendererSubsystem>(Config);
    Subsystem = Sub.get();               // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> RenderModule::tick(float DeltaSeconds) {
    (void)DeltaSeconds;

    // ① 事件轮询: 窗口关闭/退出请求 -> QuitRequested, 主循环正常停止
    if (!Subsystem->renderer().pollEvents()) {
        return std::unexpected(infra::makeQuitRequestedError("用户请求关闭窗口"));
    }

    // ② 帧输入快照(本模块每帧采集一次; ui/game 同帧只读, 边沿不重复消费)
    Subsystem->captureFrameInput();

    // ③ 窗口像素尺寸变化 -> 交换链重建(RhiThread 内执行)
    uint32_t ResizeWidth = 0, ResizeHeight = 0;
    if (Subsystem->renderer().takePendingResize(ResizeWidth, ResizeHeight)) {
        rhi::RhiSystem::self().onResize(ResizeWidth, ResizeHeight);
    }
    return {};
}

} // namespace pictor
