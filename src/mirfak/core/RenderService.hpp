#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// RenderService.hpp — 渲染服务门面(实时路径)
// ============================================================================
//
// RenderService 是 mirfak 面向引擎/游戏层的唯一入口(实时窗口渲染):
//   initialize()  须在 rhi::RhiSystem 就绪后调用(引擎 RendererSubsystem
//                 负责窗口 + RhiSystem; 本服务只消费其设备/交换链/槽位);
//   renderFrame() 一帧全流程: beginFrame(RhiSystem 槽位)→ 构建 + 执行
//                 RDG(场景 + UI)→ 呈现屏障 → submitFrame;
//   shutdown()    逆序释放设备侧缓存(RHI 仍由引擎关闭)。
//
// 帧编排当前在调用线程上顺序执行; RenderThread 迁移(游戏线程 → 渲染
// 线程的双缓冲提交)是后续里程碑, 接口保持线程无关。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <optional>

#include <mirfak/core/RenderSettings.hpp>

namespace pictor::mirfak {

class RenderBackend;

namespace scene { struct SceneSubmission; }
namespace ui { struct UISubmission; }

enum class EFrameStatus : uint8_t
{
    Rendered,           // 已录制并提交
    Skipped,            // 无可用槽位/交换链过期(等待重建)
    SwapchainOutOfDate, // 交换链尺寸失效, 调用方应触发 resize
    DeviceLost          // 设备丢失, 需要整体重建
};

class PICTOR_CORE_API RenderService
{
public:
    static RenderService& self() noexcept;

    RenderService(RenderService const&) = delete;
    RenderService& operator=(RenderService const&) = delete;

    /** @brief 初始化设备侧缓存(要求 rhi::RhiSystem 已初始化)。 */
    bool initialize(RenderSettings const& Settings);

    /** @brief 逆序释放缓存; 幂等。 */
    void shutdown() noexcept;

    [[nodiscard]] bool isInitialized() const noexcept;

    /**
     * @brief 录制并提交一帧(场景 + 可选 UI)。
     * @param Submission 场景帧交换包(会被移动进渲染场景投影)
     * @param Ui         可选 UI 提交(绘制列表集合)
     * @param FrameIndex 全局帧号(上传槽位取模)
     */
    EFrameStatus renderFrame(scene::SceneSubmission const& Submission,
                             ui::UISubmission const* UiSubmission,
                             uint64_t FrameIndex);

    void setSettings(RenderSettings Settings);
    [[nodiscard]] RenderSettings const& settings() const noexcept;

    /**
     * @brief UI 逻辑尺寸(逻辑点; 0 = 与交换链像素一致 → DPI=1 约定).
     * @note 每帧可调; 不推进设置版本(不进帧图计划缓存键), 仅影响本帧 View.
     */
    void setUiLogicalSize(uint32_t Width, uint32_t Height) noexcept;

    /** @brief 设备侧缓存集(网格/材质/着色器等注册入口)。 */
    [[nodiscard]] RenderBackend& backend() noexcept;

    /** @brief 最近完成帧的 GPU 时长(时间戳查询; 不支持时为 nullopt)。 */
    [[nodiscard]] std::optional<double> lastGpuFrameTimeNs() const noexcept;

private:
    RenderService();
    ~RenderService();

    struct Impl;
    std::unique_ptr<Impl> Impl;
};

} // namespace pictor::mirfak
