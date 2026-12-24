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
#include <mirfak/scene/Scene.hpp>

namespace pictor::mirfak {

class RenderBackend;

namespace scene {
class RenderScene;
class DebugDrawList;
}

namespace ui { struct UISubmission; }

namespace render {

/** @brief 帧视图: backbuffer 导入描述 + 逻辑尺寸 + 相机(多视图参数化)。 */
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
    // 帧时钟通道(W6-1 时间系统): 游戏线程随帧包传入, 渲染线程消费 ——
    // TimeSeconds 写入帧级 UBO FrameParams.y(太阳/着色器动画时间源),
    // DeltaSeconds 驱动雨滴等帧率无关模拟(RainPass)。
    float TimeSeconds{0.0f};
    float DeltaSeconds{0.0f};
    // 相机(W4 多视图参数化: SceneCapture/3DView 子图传入自己的相机;
    // 主帧路径由 RenderService 以 Scene.camera() 填充, 行为与旧实现一致)。
    scene::CameraComponent Camera{};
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
     * @brief 着色器热重载后管线失效(评审修复 2026-12-24): ShaderLibrary::
     *        pollHotReload 已替换模块, 但 ensure*Pipeline 缓存与布局仍引用
     *        旧模块 —— 重置全部管线/布局缓存与引用这些布局的绑定组缓存,
     *        下一帧按需用新模块重建。仅渲染线程调用(recordFrame 帧首,
     *        与录制串行); 不触碰帧 ring 缓冲/白图等设备级资源。
     * @note  UI 管线缓存(UIRenderer)不在本类 —— 其失效接口在 ui/ 目录,
     *        另行接入(见 RenderService::recordFrame 的 TODO)。
     */
    void invalidatePipelines() noexcept;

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
