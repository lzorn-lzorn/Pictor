#pragma once
// ============================================================================
// SceneRenderGraph.hpp — 帧图编排(Pass 注册表 + 场景级共享资源 → backbuffer)
// ============================================================================
//
// 把一帧拆成 RDG Pass(注册表见 IScenePass.hpp, 注册序):
//   ShadowPass    1 级联方向光阴影(scene_depth, D16)
//   GeometryPass  场景网格(scene_unlit, SceneColor RGBA16F + Depth D32)
//   DebugLinesPass 调试线(LineList, 同 SceneColor/Depth Load=Load)
//   AtmospherePass/ParticlePass  渲染实现挂点 stub(注册但不产出 Pass)
//   BloomPass    bright → 9-tap H/V 模糊(半分辨率 ping-pong)→ composite
//   UIPass       UI 绘制列表(ui_rect, backbuffer, alpha 混合)
// backbuffer 为外部导入(实时 = 交换链图像; 离线 = 离屏纹理), Present 屏障
// 由调用方(RenderService / OfflineSession)在 execute 之后自行插入。
//
// 场景级共享 UBO: set0 = { 帧常量 256B, 灯光数组 7184B, 阴影组合采样器 }
// (布局契约见 SceneShaderLayout.hpp), 每对象 push 80B 不变。
// composite 输出到 backbuffer(场景色 RGBA16F → backbuffer, ClearBackbuffer
// 时 Load=Clear); UI Pass 仍在 backbuffer(多列表经 Backend->ui().prepare)。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>

#include <mirfak/core/RenderSettings.hpp>
#include <mirfak/rdg/RDG.hpp>

namespace pictor::mirfak {

class RenderBackend;

namespace scene {
class RenderScene;
class DebugDrawList;
}

namespace ui { struct UISubmission; }

namespace render {

/** @brief 帧视图: backbuffer 导入描述 + 逻辑尺寸。 */
struct FrameView
{
    uint32_t Width{0}, Height{0};                       // 像素
    uint32_t LogicalWidth{0}, LogicalHeight{0};         // 逻辑(UI 正交投影; = 像素/DpiScale)
    float DpiScale{1.0f};                               // 逻辑点 → 像素缩放(Retina ≥1)
    rhi::EFormat BackbufferFormat{rhi::EFormat::BGRA8_sRGB};
    std::shared_ptr<rhi::RImage> BackbufferImage;       // 导入(交换链或离屏)
    std::shared_ptr<rhi::RImageView> BackbufferView;
    bool ClearBackbuffer{true};
    rhi::ClearColorValue ClearColor{0.02f, 0.02f, 0.03f, 1.0f};
    uint32_t FrameSlot{0};                              // 上传槽位(取模于帧数)
    uint32_t FrameIndex{0};
};

class SceneRenderGraph
{
public:
    explicit SceneRenderGraph(RenderBackend& Backend);
    ~SceneRenderGraph();

    SceneRenderGraph(SceneRenderGraph const&) = delete;
    SceneRenderGraph& operator=(SceneRenderGraph const&) = delete;

    void setSettings(RenderSettings const& Settings) noexcept;

    /**
     * @brief 装配期预置(主线程, 渲染线程启动前调用): 一次性上传设备级阴影
     *        白图(1×1 D16)。渲染线程 build 期的直提提交(独立命令列表 +
     *        Queue->submit + Fence->wait)与 RhiThread 的帧提交并发使用同一
     *        VkQueue, 属外部同步违规(实机 vkQueueSubmit2 THREADING ERROR);
     *        预置把这次直提挪到"无并发窗口"(渲染线程未启动、RhiThread 无
     *        在途任务), build 内的惰性路径保留为失败兜底.
     * @return 成功 true; 失败 false(调用方告警, build 期兜底重试).
     */
    bool preflightDeviceResources();

    /**
     * @brief 向 RDG 声明整帧 Pass(阴影 + 几何 + 调试 + 后处理 + UI)。
     * @param Ui 可选 UI 提交(nullptr 或全空列表 = 跳过 UI Pass); 多列表经
     *            Backend->ui().prepare(span) 合并, ReuseUIBuffers =
     *            所有列表 !Changed(内部判定)。
     */
    void build(rdg::RDG& Graph, FrameView const& View,
               scene::RenderScene const& Scene,
               scene::DebugDrawList const* DebugLines,
               ui::UISubmission const* UISubmission);

    /** @brief 设备失效: 清空管线缓存(着色器/网格/材质经 RenderBackend)。 */
    void invalidateDeviceResources() noexcept;

    /**
     * @brief 录制异常回滚(RenderService 异常路径调用, 与 UIRenderer::
     *        onFrameRecordingReset 对称): 本帧已录制的白图上传随命令列表
     *        reset 作废 —— 重新挂起上传标记, 下帧 WhiteUploadPass 重录,
     *        否则白图保持 Undefined 且永不再试(阴影禁用路径采样未定义深度)。
     */
    void onFrameRecordingReset() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    RenderBackend* Backend{nullptr};
    RenderSettings Settings;
};

} // namespace render
} // namespace pictor::mirfak
