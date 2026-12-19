//
// RendererSubsystem.cpp — 渲染子系统实现(自 Initializer 迁出)
//

#include <engine/renderer/RendererSubsystem.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderService.hpp>

#include <memory>

DECLARE_LOG_CATEGORY(LogRender, "#26A69A");

namespace pictor {

RendererSubsystem::RendererSubsystem(EngineConfig const& InConfig)
    : Config(InConfig) {
}

void RendererSubsystem::declare(DependencyBuilder& Deps) {
    Deps.inStage(EStage::Presentation);
    // TODO: 待 PlatformSubsystem(窗口/输入)落地后, 渲染改为
    //       Deps.require("platform", EReadiness::CoreReady);
    //       当前窗口职责暂留在本子系统内部.
}

std::expected<void, infra::TaskError> RendererSubsystem::onInitialize(infra::JobContext& /*Ctx*/) {
    // 异常(如 SDL/Vulkan 初始化失败)由图的节点 thunk 捕获并转为 NodeFailed,
    // 触发可达后继取消.
    Renderer = std::make_unique<render::Renderer>(Config.Title, Config.WindowWidth, Config.WindowHeight);

    // RHI 系统: 后端/设备/交换链/帧槽位, 并启动 RhiThread(专用提交线程);
    // 交换链的全部操作(acquire/present/recreate)由 RhiThread 独占执行.
    if (!rhi::RhiSystem::self().initialize(Renderer->nativeWindowHandle(),
                                           Renderer->pixelWidth(), Renderer->pixelHeight(),
                                           2 /*frames in flight*/)) {
        Renderer.reset();
        return std::unexpected(infra::makeScopeFailedError("RHI 系统初始化失败(后端/表面不可用)"));
    }
    LOG_INFO(LogRender, "RHI 系统就绪(RhiThread 已启动, {} 帧在途)", 2);

    // mirfak 渲染服务: 设备侧缓存(着色器/材质/网格/UI) + 帧编排(RDG).
    // 渲染器子系统负责渲染执行; 场景数据由 gameplay 提供, 渲染服务只消费.
    mirfak::RenderSettings Settings;
    Settings.MaxFramesInFlight = rhi::RhiSystem::self().framesInFlight();
    if (!mirfak::RenderService::self().initialize(Settings)) {
        rhi::RhiSystem::self().shutdown();
        Renderer.reset();
        return std::unexpected(infra::makeScopeFailedError("mirfak 渲染服务初始化失败"));
    }
    LOG_INFO(LogRender, "渲染服务就绪(mirfak: RDG/材质/场景/UI)");
    return {};
}

void RendererSubsystem::onShutdown() noexcept {
    // 顺序: 排空在途帧(槽位 fence)-> 渲染服务缓存(管线/网格/UI)-> RHI;
    // gameplay 经逆拓扑先于本子系统关闭, 此时已无场景引用 GPU 资产.
    if (rhi::RhiSystem::self().isInitialized()) {
        rhi::RhiSystem::self().waitForAllFrames();
    }
    mirfak::RenderService::self().shutdown();
    rhi::RhiSystem::self().shutdown();
    Renderer.reset();
}

} // namespace pictor
