//
// RenderModule.cpp — 渲染子模块实现
//

#include <engine/module/RenderModule.hpp>

#include <engine/renderer/RendererSubsystem.hpp>

#include <mirfak/core/RenderService.hpp>

#include <infra/rhi/RhiSystem.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>

namespace pictor {

namespace {
    /** @brief 连续 Skipped 帧数阈值(≈1s @60fps): 超出即主动投递当前尺寸重建。 */
    constexpr uint32_t SkippedRebuildThreshold = 60;
    /** @brief 设备丢失重建失败后的冷却时间(秒)。 */
    constexpr float DeviceLostRetryInterval = 1.0f;
} // namespace

RenderModule::RenderModule(infra::InfraDriver& InDriver)
    : Driver(InDriver) {
}

void RenderModule::registerSubsystems(ISubsystemRegistry& Registry) {
    auto Sub = std::make_unique<RendererSubsystem>(Driver);
    Subsystem = Sub.get();               // 保留访问指针; 所有权随注册转移
    Registry.add(std::move(Sub));
}

std::expected<void, infra::TaskError> RenderModule::tick(float DeltaSeconds) {
    // ① 底座事件泵 + 帧输入快照(每帧一次; ui/game 同帧只读)
    infra::FrameInputState const& Input = Driver.pollFrameInput();
    if (Input.QuitRequested) {
        return std::unexpected(infra::makeQuitRequestedError("用户请求关闭窗口"));
    }
    Subsystem->captureFrameInput(Input);

    // ② 窗口像素尺寸变化 -> 投递渲染线程(W4: 帧首消费并重建交换链,
    //    重建在 RhiThread 内执行; 主线程不再直调 RhiSystem)。
    //    去重(评审 2026-12-23 实机): 交互式拖拽调整大小时 SDL 对同一尺寸连发
    //    两次像素事件(实测日志 6ms 内两次"消费 resize"同一尺寸), 每次都触发
    //    完整交换链重建(waitIdle + recreate)造成拖拽卡顿 —— 同尺寸且与当前
    //    交换链一致时跳过.
    if (Input.HasResize) {
        uint32_t const SwapW = pictor::rhi::RhiSystem::self().swapchainWidth();
        uint32_t const SwapH = pictor::rhi::RhiSystem::self().swapchainHeight();
        bool const SameAsLast = (LastResizeWidth == Input.ResizeWidth &&
                                 LastResizeHeight == Input.ResizeHeight);
        bool const SameAsSwapchain = (SwapW == Input.ResizeWidth && SwapH == Input.ResizeHeight);
        if (!SameAsSwapchain && !SameAsLast) {
            pictor::mirfak::RenderService::self().enqueueResize(Input.ResizeWidth, Input.ResizeHeight);
        }
        LastResizeWidth = Input.ResizeWidth;
        LastResizeHeight = Input.ResizeHeight;
    }

    // ③ UI 逻辑尺寸/DPI 每帧推送(P1-1): 窗口逻辑点尺寸 + DpiScale 经设置
    //    副本随下一帧包快照传递, 渲染线程据此 FrameView.Logical* =
    //    像素/DpiScale(Retina 下 UI 逻辑点 1:1 映射物理帧缓冲, 不再减半)。
    //    接线: UIModule 无需任何新调用 —— 本模块每帧从窗口平台状态取度量。
    auto& Service = pictor::mirfak::RenderService::self();
    render::WindowMetrics const Metrics = Subsystem->windowMetrics();
    Service.setUILogicalSize(
        static_cast<uint32_t>(std::max(1.0f, Metrics.LogicalWidth)),
        static_cast<uint32_t>(std::max(1.0f, Metrics.LogicalHeight)));
    Service.setUIDpiScale(Metrics.DpiScale);

    // ④ 设备丢失重建闭环(P1-4): 检测到 DeviceLost 即整链重建(停渲染线程 →
    //    清 GPU 缓存 → 释放服务/RHI → 重建 RHI/服务/渲染线程), 带冷却防止
    //    重建失败时每帧重锤。
    if (Subsystem->isDeviceLost()) {
        DeviceLostCooldown += DeltaSeconds;
        if (DeviceLostCooldown >= DeviceLostRetryInterval) {
            DeviceLostCooldown = 0.0f;
            if (Subsystem->tryRecoverDevice()) {
                ConsecutiveSkips = 0;
            }
            // 失败: 保持关闭态, 下一冷却周期重试。
        }
        return {};
    }
    DeviceLostCooldown = 0.0f;

    // ⑤ 无尺寸变化的 OutOfDate 不得永久跳帧(P1-4): 交换链过期但无 resize
    //    事件时连续 Skipped/OutOfDate 超过阈值, 按当前尺寸主动投递重建请求,
    //    打破 "跳过 → 等 resize → 无 resize → 再跳过" 的死循环。
    //    评审修复(2026-12-22 实机): 首帧渲染完成之前 lastFrameStatus 为初始
    //    Skipped —— 若立即计数, 启动后 ~60 个 tick(约 180ms)即误触发一次
    //    等尺寸 resize(实测日志 58.048/58.223 两次消费), 造成一次无谓的
    //    waitIdle + 交换链重建. 须先观察到至少一次 Rendered 才参与自愈.
    if (Service.isInitialized()) {
        pictor::mirfak::EFrameStatus const Status = Service.lastFrameStatus();
        if (Status == pictor::mirfak::EFrameStatus::Rendered) {
            EverRendered = true;
            ConsecutiveSkips = 0;
        } else if (EverRendered &&
                   (Status == pictor::mirfak::EFrameStatus::Skipped
                    || Status == pictor::mirfak::EFrameStatus::SwapchainOutOfDate)) {
            ++ConsecutiveSkips;
        }
        if (EverRendered && ConsecutiveSkips >= SkippedRebuildThreshold) {
            ConsecutiveSkips = 0;
            auto const& System = pictor::rhi::RhiSystem::self();
            if (System.isInitialized()) {
                Service.enqueueResize(System.swapchainWidth(), System.swapchainHeight());
            }
        }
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
