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
    /**
     * @brief 构造 UI 渲染器。
     * @param FrameSlots 在途帧数(与 RhiSystem 槽位数一致): 顶点/索引/UBO/
     *                  纹理上传 staging 均按该值做槽位 ring, 槽位 fence
     *                  退休后才覆写, 消除跨帧撕裂。
     */
    explicit UIRenderer(rhi::RDevice& Device, uint32_t FrameSlots = 2);
    ~UIRenderer();

    UIRenderer(UIRenderer const&) = delete;
    UIRenderer& operator=(UIRenderer const&) = delete;

    /**
     * @brief 上传多张绘制列表(合并进同一 VB/IB; 命令已加合并基偏移)。
     * @param Lists        本帧参与合并的绘制列表(空命令列表自动跳过;
     *                     全部为空 → 返回 false)
     * @param ReuseBuffers 保留模式: 所有列表均未变更(Changed=false)且数据
     *                     纪元未推进、列表组成与各列表尺寸序列同本槽位上次
     *                     上传、容量足够时复用本槽位 GPU 缓冲; 任一条件不
     *                     满足则重建/重传。
     * @return false 表示无内容可绘制。
     * @note  Changed 标志只读(跨线程归属契约见 UI.hpp: 生产端每帧重写原件,
     *        渲染线程只读帧包副本; 任何一侧都不得清除对方持有的对象 —— 旧
     *        "record 后由调用方清 Changed"约定作废)。命令的 FirstVertex/
     *        FirstIndex 已加本列表基偏移, record 直接消费。
     * @note  预扫描对每个列表调用 UIDrawList::validate(): 校验失败(命令/顶点/
     *        索引区间不合法)记日志并整体跳过该列表。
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
     * @param LogicalW/H       逻辑坐标尺寸(正交投影; 渲染线程上游已按
     *                         DpiScale 换算为 像素/DpiScale)
     * @param BackbufferFormat 真实渲染目标格式(管线签名; SceneRenderGraph
     *                         以 View.BackbufferFormat 传入 —— 实时交换链
     *                         格式或离线 RGBA8_UNorm 等, 管线按格式缓存)。
     */
    void record(rhi::RCommandList& CommandList, uint32_t Width, uint32_t Height,
                uint32_t LogicalWidth, uint32_t LogicalHeight,
                rhi::EFormat BackbufferFormat = rhi::EFormat::BGRA8_sRGB);

    /**
     * @brief 注册 UI 纹理(RGBA8 整张上传; 返回槽位 id, 0 = 失败/白图).
     * 任意线程可调: 仅把"创建 + 首传"命令与像素副本投递进渲染线程命令队列,
     * 不触碰任何设备资源; GPU 对象创建/上传发生在渲染线程帧首
     * (drainTextureCommands), 槽位在 unregisterTexture 被渲染线程消费后回收。
     */
    [[nodiscard]] uint32_t registerTexture(uint32_t Width, uint32_t Height,
                                           std::span<uint8_t const> Pixels);

    /** @brief 子矩形更新(图集脏区; 任意线程可调, 投递渲染线程队列). */
    void updateTextureRegion(uint32_t Slot, uint32_t X, uint32_t Y, uint32_t Width, uint32_t Height,
                             std::span<uint8_t const> Pixels);

    /**
     * @brief 释放槽位(幂等; 任意线程可调)。销毁命令由渲染线程帧首消费,
     *        随后槽位进入回收池供 registerTexture 复用。
     */
    void unregisterTexture(uint32_t Slot) noexcept;

    /** @brief 设备失效: 清空管线/缓冲/白图缓存(纹理槽位保留像素副本, 可重建)。 */
    void invalidateDeviceResources() noexcept;

    /**
     * @brief 管线失效(着色器热重载接线; 渲染线程调用, 与 prepare/record 串行):
     *        仅重置管线与其依赖的布局/绑定组缓存 —— Pipelines、Layout、
     *        UboLayout/TexLayout、各槽位 Set0、白图 Set1 与注册纹理 Set1;
     *        **不清空** VB/IB/视口 UBO/白图/注册纹理等几何与资源缓存(下帧
     *        复用)。懒重建路径(ensureBindLayouts/ensureSet0/ensurePipeline/
     *        纹理 Set1 懒重建)下帧自动恢复, 着色器模块经 ShaderLib 取热重载
     *        后的新模块重建管线。
     */
    void invalidatePipelines() noexcept;

    /**
     * @brief 设置本帧渲染线程使用的槽位 ring 索引(渲染线程在帧首调用;
     *        prepare/record/drain 共享该索引)。调用方按 frameSlots() 取模;
     *        越界时钳制到末槽并告警(不再静默取模包装)。
     */
    void setFrameSlot(uint32_t SlotIndex) noexcept;

    /** @brief 帧槽位数(与构造参数一致; 供调用方取模)。 */
    [[nodiscard]] uint32_t frameSlots() const noexcept;

    /**
     * @brief 渲染线程帧首消费纹理命令队列(必须在渲染通道外、帧命令列表
     *        begin 之后调用): 创建/销毁纹理、建 Set1、录制 staging 上传
     *        (白图一并在此上传)。主线程只入队, 本函数是唯一消费点。
     * @note 无待处理命令时仍执行白图/布局的一次性懒建(零成本幂等)。
     */
    void drainTextureCommands(rhi::RCommandList& CommandList) noexcept;

    /**
     * @brief 本帧命令列表被整体 reset(录制异常路径)时调用: drain 里录制的
     *        上传/屏障未在 GPU 执行 —— 回滚本帧新建纹理与白图的"已上传"
     *        状态, 下一帧按 Undefined 重新上传(既有纹理维持 ShaderReadOnly)。
     */
    void onFrameRecordingReset() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak::ui
