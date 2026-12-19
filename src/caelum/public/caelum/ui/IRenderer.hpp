// IRenderer.hpp — 渲染器接口(依赖反转, §4.1): UI 内核产出数据, 渲染器消费.
//
// 引擎接入点 1: 实现本接口后注入(当前引擎侧实现待建, 设计文档 M2b;
// headless 场景由测试/工具侧的记录型实现承接).
// 提交契约: submitDrawList 提交时复制, 调用后可复用或清空;
// ReuseBuffers 为保留模式提示(数据与上帧一致 → 复用 GPU 缓冲跳过上传, §4.4).

#pragma once

#include <caelum/ui/DrawList.hpp>

namespace caelum::ui {

// UI 渲染模式.
enum class EUIMode : std::uint8_t
{
    Immediate,   // 立即模式: 每帧重新布局/重建/上传
    Retained,    // 保留模式(默认): 仅失效时重算, 复用上次结果
};

class IUIRenderer
{
public:
    virtual ~IUIRenderer() = default;

    // 成功时开始帧(必须配对 endFrame); 返回 false 时未开始帧.
    virtual bool CanBeginFrame(UIFrameInfo const& Frame) = 0;

    // 提交绘制列表; 须在成功开始帧后、结束帧前调用; 各次调用按顺序绘制.
    virtual void SubmitDrawList(UIDrawList const& DrawList, bool ReuseBuffers = false) = 0;

    virtual void EndFrame() = 0;

    // 渲染器当前所处的 UI 模式(驱动是否启用增量布局与绘制).
    [[nodiscard]] virtual EUIMode GetUIMode() const noexcept = 0;

    // 纹理协议: RGBA8; 整张创建 / 子矩形更新(图集脏区, §4.5).
    virtual TextureHandle CreateTexture(UITextureData const& Data) = 0;
    virtual void UpdateTexture(TextureHandle Texture, UITextureUpdate const& Update) = 0;
    virtual void DestroyTexture(TextureHandle Texture) = 0;

protected:
    IUIRenderer() = default;
};

} // namespace caelum::ui
