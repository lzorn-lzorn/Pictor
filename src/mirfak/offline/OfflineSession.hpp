#pragma once
// ============================================================================
// OfflineSession.hpp — 离线渲染会话
// ============================================================================
//
// 离线 = 无窗口设备 + 确定性帧 + 读回(设计提案第 5 节):
//   与实时共用 SceneRenderGraph / 材质 / 网格 / UI 渲染管线, backbuffer 由
//   离屏纹理导入; 帧不经过交换链 acquire/present, 帧号即确定性来源。
//   读回经 copyImageToBuffer + fence 等待, 输出走 IImageSink。
//
// 设备来源: rhi::RhiSystem::initializeHeadless()(infra 无窗口路径)。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <mirfak/core/RenderSettings.hpp>
#include <mirfak/offline/ImageSink.hpp>

namespace pictor::mirfak {

class RenderBackend;

namespace scene { struct SceneSubmission; class DebugDrawList; }
namespace ui { struct UIDrawList; }

namespace offline {

struct OfflineSettings
{
    uint32_t Width{640}, Height{480};
    // 渲染目标格式: RGBA8_UNorm = 线性直通写出; RGBA8_sRGB = 硬件 sRGB 编码
    // (与实时窗口 BGRA8_sRGB 外观一致, 读回字节已是 sRGB 编码)。
    rhi::EFormat Format{rhi::EFormat::RGBA8_UNorm};
    uint32_t MaxFramesInFlight{1};
    RenderSettings Render{};                           // 渲染质量档(阴影/后处理开关)
};

class OfflineSession
{
public:
    OfflineSession();
    ~OfflineSession();

    OfflineSession(OfflineSession const&) = delete;
    OfflineSession& operator=(OfflineSession const&) = delete;

    /** @brief 创建 headless 设备与后端缓存; 失败返回 false。 */
    bool initialize(OfflineSettings const& Settings);

    void shutdown() noexcept;
    [[nodiscard]] bool isInitialized() const noexcept;

    /**
     * @brief 确定性渲染一帧(无交换链; 帧号决定一切时序)。
     * @param Ui 可选 UI 覆盖层
     * @return 录制并提交成功
     */
    bool renderFrame(scene::SceneSubmission const& Submission,
                     ui::UIDrawList const* UIDrawList,
                     uint64_t FrameIndex);

    /**
     * @brief 等待 GPU 完成并读回渲染目标到 CPU 缓冲。
     * @return 像素字节(紧密排列, 行序自上而下); 失败返回空。
     */
    [[nodiscard]] std::vector<std::byte> readback();

    /** @brief 读回并写出: 内部执行 readback(消费在途帧), 经 Sink 写出。
     *  @return 需要存在在途帧且 Sink.write 完整写出成功(H7 契约); 无在途帧/
     *          读回失败/写出失败返回 false。 */
    bool save(std::string_view Path, IImageSink& Sink);

    /** @brief 更新渲染设置(质量档/后处理开关; 帧图计划缓存按版本失效)。 */
    void setSettings(RenderSettings Settings);

    [[nodiscard]] uint32_t width() const noexcept;
    [[nodiscard]] uint32_t height() const noexcept;
    [[nodiscard]] rhi::EFormat format() const noexcept;

    /** @brief 设备侧缓存(注册网格/材质供渲染帧使用)。 */
    [[nodiscard]] RenderBackend& backend() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
};

} // namespace offline
} // namespace pictor::mirfak
