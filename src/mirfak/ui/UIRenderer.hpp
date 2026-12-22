#pragma once
// ============================================================================
// UIRenderer.hpp — UI 渲染器(绘制列表 → GPU 命令)
// ============================================================================
//
// 两条模式路径的唯一下沉点:
//   prepare(List(s), ReuseBuffers) —— 上传顶点/索引(ReuseBuffers 且未变则跳过);
//   record(Cmd, ...)                —— 在 UI Pass 内录制(管线/UBO/白图已缓存)。
// 顶点/索引缓冲按需增长(增长后旧缓冲经设备引用计数交还)。
//
// 多列表: prepare(std::span<UIDrawList const>) 把一帧内多张绘制列表紧密
//   拼接进同一 VB/IB(容量按总尺寸倍增), 每条 UIDrawCommand 的 FirstVertex/
//   FirstIndex 加上本列表在合并中的基偏移; record 依次录制合并后的全部命令。
//   单列表 prepare(UIDrawList const&) 为 span 长度 1 的兼容重载。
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
     * @brief 上传多张绘制列表(合并进同一 VB/IB; 命令已加合并基偏移)。
     * @param Lists        本帧参与合并的绘制列表(空命令列表自动跳过;
     *                     全部为空 → 返回 false)
     * @param ReuseBuffers 保留模式: 所有列表均未变更(Changed=false)且
     *                     列表组成与各列表尺寸序列同上一帧、容量足够时
     *                     复用 GPU 缓冲; 任一条件不满足则重建/重传。
     * @return false 表示无内容可绘制。
     * @note  Changed 标志只读 —— record 后由调用方负责清 Changed(约定不变);
     *        命令的 FirstVertex/FirstIndex 已加本列表基偏移, record 直接消费。
     */
    [[nodiscard]] bool prepare(std::span<UIDrawList const> Lists, bool ReuseBuffers);

    /**
     * @brief 上传单张绘制列表(兼容旧调用的重载; 等价于 span 长度 1 的
     *        多列表版本, 语义与旧 API 完全一致)。
     * @return false 表示无内容可绘制。
     */
    [[nodiscard]] bool prepare(UIDrawList const& List, bool ReuseBuffers);

    /**
     * @brief 录制 prepare 上传的全部命令(单列表/多列表合并后的同一条流;
     *        须在 UI Pass 的渲染作用域内调用)。
     * @param Width/Height     渲染目标像素尺寸(视口/scissor)
     * @param LogicalW/H       逻辑坐标尺寸(正交投影)
     * @param BackbufferFormat 真实渲染目标格式(管线签名; SceneRenderGraph
     *                         以 View.BackbufferFormat 传入 —— 实时交换链
     *                         格式或离线 RGBA8_UNorm 等, 管线按格式缓存)。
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
