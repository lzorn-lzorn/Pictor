#pragma once
// ============================================================================
// SceneRenderGraph.hpp — 帧图编排(几何 + 调试 + UI → backbuffer)
// ============================================================================
//
// 把一帧拆成 RDG Pass:
//   GeometryPass  场景网格(scene_unlit, 深度附件) + 调试线(LineList)
//   UiPass        UI 绘制列表(ui_rect, 无深度, alpha 混合)
// backbuffer 为外部导入(实时 = 交换链图像; 离线 = 离屏纹理), Present 屏障
// 由调用方(RenderService / OfflineSession)在 execute 之后自行插入。
//
// Pass 注册表(IScenePass)为阴影/大气/粒子/后处理等后续里程碑预留挂点;
// v1 内置几何 + UI 两条, 光照走 scene_unlit 的帧级 UBO(单主光近似)。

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

namespace ui { struct UIDrawList; }

namespace render {

/** @brief 帧视图: backbuffer 导入描述 + 逻辑尺寸。 */
struct FrameView
{
    uint32_t Width{0}, Height{0};                       // 像素
    uint32_t LogicalWidth{0}, LogicalHeight{0};         // 逻辑(UI 正交投影)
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
     * @brief 向 RDG 声明整帧 Pass(几何 + 调试 + UI)。
     * @param Ui 可选 UI 绘制列表(空则跳过 UI Pass)
     * @param ReuseUiBuffers 保留模式提示(Changed=false 时复用缓冲)
     */
    void build(rdg::RDG& Graph, FrameView const& View,
               scene::RenderScene const& Scene,
               scene::DebugDrawList const* DebugLines,
               ui::UIDrawList const* UiDrawList, bool ReuseUiBuffers);

    /** @brief 设备失效: 清空管线缓存(着色器/网格/材质经 RenderBackend)。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    RenderBackend* Backend{nullptr};
    RenderSettings Settings;
};

} // namespace render
} // namespace pictor::mirfak
