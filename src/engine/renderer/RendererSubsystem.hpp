#pragma once
// ============================================================================
// RendererSubsystem.hpp — 渲染子系统实现(RenderModule 的载荷)
// ============================================================================
//
// 职责: SDL3 窗口 + RHI 系统(后端/设备/交换链/帧槽位 + RhiThread)+
// mirfak 渲染服务(RDG/材质/场景/UI)的启动与逆拓扑关闭。原内嵌于
// Initializer.cpp, 随模块化重构迁出 —— 现在由 RenderModule 注册进引擎,
// ui / game 模块经注册表 find("renderer") 获得本子系统指针做跨模块接线。
//
// 帧输入快照约定: Renderer::takeMouseState 会消费按压/释放边沿, 因此只能
// 每帧调用一次 —— 由 RenderModule::tick 采集到 frameMouse(), ui / game
// 模块同帧只读快照, 保证边沿对两个消费者一致可见。

#include <expected>
#include <memory>

#include <infra/task/TaskError.hpp>

#include <engine/Engine.hpp>
#include <engine/initializer/EngineSubsystem.hpp>
#include <engine/renderer/Renderer.h>

namespace pictor {

// 渲染子系统: SDL 窗口 + RHI 系统 + mirfak 渲染服务.
class RendererSubsystem final : public IEngineSubsystem {
public:
    explicit RendererSubsystem(EngineConfig const& InConfig);

    std::string_view name() const noexcept override { return "renderer"; }

    // SDL 窗口 + Vulkan 实例/设备/交换链必须在主线程创建
    infra::ENamedThread affinity() const noexcept override { return infra::ENamedThread::Main; }

    void declare(DependencyBuilder& Deps) override;

    std::expected<void, infra::TaskError> onInitialize(infra::JobContext& Ctx) override;

    void onShutdown() noexcept override;

    // 窗口与事件轮询(RenderModule 的 tick 与 ui/game 的输入来源)
    [[nodiscard]] render::Renderer& renderer() noexcept { return *Renderer; }

    /**
     * @brief 采集本帧输入快照(RenderModule::tick 每帧调用一次; 消费边沿)
     */
    void captureFrameInput() noexcept { FrameMouse = Renderer->takeMouseState(); }

    /**
     * @brief 本帧输入快照(同帧只读; 见文件头约定)
     */
    [[nodiscard]] render::MouseState const& frameMouse() const noexcept { return FrameMouse; }

private:
    EngineConfig Config;
    std::unique_ptr<render::Renderer> Renderer;
    render::MouseState FrameMouse;
};

} // namespace pictor
