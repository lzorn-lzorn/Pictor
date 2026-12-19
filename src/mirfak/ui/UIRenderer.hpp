#pragma once
// ============================================================================
// UIRenderer.hpp — UI 渲染器(绘制列表 → GPU 命令)
// ============================================================================
//
// 两条模式路径的唯一下沉点:
//   prepare(List, ReuseBuffers) —— 上传顶点/索引(ReuseBuffers 且未变则跳过);
//   record(Cmd, ...)            —— 在 UI Pass 内录制(管线/UBO/白图已缓存)。
// 顶点/索引缓冲按需增长(增长后旧缓冲经设备引用计数交还)。
//
// UI 管线: ui_rect 着色器, Set0 = 视口 UBO(正交投影), Set1 = 白图,
// 每命令 push constants(圆角/纹理开关/矩形); 裁剪矩形 → scissor。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>
#include <span>

#include <mirfak/ui/UI.hpp>

namespace pictor::mirfak::ui {

class UIRenderer
{
public:
    explicit UIRenderer(rhi::RDevice& Device);
    ~UIRenderer();

    UIRenderer(UIRenderer const&) = delete;
    UIRenderer& operator=(UIRenderer const&) = delete;

    /**
     * @brief 上传绘制列表(ReuseBuffers 且 Changed=false 时跳过)。
     * @return false 表示无内容可绘制。
     */
    [[nodiscard]] bool prepare(UIDrawList const& List, bool ReuseBuffers);

    /**
     * @brief 录制 UI 绘制(须在 UI Pass 的渲染作用域内调用)。
     * @param Width/Height     渲染目标像素尺寸(视口/scissor)
     * @param LogicalW/H       逻辑坐标尺寸(正交投影)
     * @param BackbufferFormat 渲染目标格式(管线签名; 默认交换链 BGRA8_sRGB)
     */
    void record(rhi::RCommandList& CommandList, uint32_t Width, uint32_t Height,
                uint32_t LogicalWidth, uint32_t LogicalHeight,
                rhi::EFormat BackbufferFormat = rhi::EFormat::BGRA8_sRGB);

    /**
     * @brief 注册 UI 纹理(RGBA8 整张上传; 返回槽位 id, 0 = 失败/白图).
     * 纹理生命周期与槽位绑定, unregisterTexture 释放.
     */
    [[nodiscard]] uint32_t registerTexture(uint32_t Width, uint32_t Height,
                                           std::span<uint8_t const> Pixels);

    /** @brief 子矩形更新(图集脏区). */
    void updateTextureRegion(uint32_t Slot, uint32_t X, uint32_t Y, uint32_t Width, uint32_t Height,
                             std::span<uint8_t const> Pixels);

    /** @brief 释放槽位(幂等; 后续绘制回落到白图). */
    void unregisterTexture(uint32_t Slot) noexcept;

    /** @brief 设备失效: 清空管线/缓冲/白图缓存。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak::ui
