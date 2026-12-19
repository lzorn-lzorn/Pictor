// CaelumMirfakBackend.hpp — caelum::ui::IUIRenderer 的 mirfak 实现(M2b).
//
// 职责: caelum 绘制列表 → mirfak UIDrawList(顶点布局对齐, 直接平移) +
// 纹理协议(caelum TextureHandle → UIRenderer 槽位); 提交契约:
//   * UiModule::tick 内 caelum Root.frame() 驱动 begin/submit/end;
//   * Game::tick 经 mirfakList() 取本帧列表提交 RenderService(保留模式,
//     未变更帧复用 GPU 缓冲).
// 线程契约: 主线程(与 UI/渲染服务同线程).

#pragma once

#include <caelum/IRenderer.hpp>

#include <mirfak/ui/UI.hpp>

#include <unordered_map>

namespace pictor::mirfak::ui {
class UIRenderer;
}

namespace pictor {

class CaelumMirfakBackend final : public caelum::ui::IUIRenderer {
public:
    explicit CaelumMirfakBackend(mirfak::ui::UIRenderer& UiRenderer);
    ~CaelumMirfakBackend() override;

    CaelumMirfakBackend(CaelumMirfakBackend const&) = delete;
    CaelumMirfakBackend& operator=(CaelumMirfakBackend const&) = delete;

    bool canBeginFrame(caelum::ui::UIFrameInfo const& Frame) override;
    void submitDrawList(caelum::ui::UIDrawList const& DrawList, bool ReuseBuffers = false) override;
    void endFrame() override;
    [[nodiscard]] caelum::ui::EUIMode uiMode() const noexcept override { return caelum::ui::EUIMode::Retained; }

    caelum::ui::TextureHandle createTexture(caelum::ui::UITextureData const& Data) override;
    void updateTexture(caelum::ui::TextureHandle Texture, caelum::ui::UITextureUpdate const& Update) override;
    void destroyTexture(caelum::ui::TextureHandle Texture) override;

    // 本帧 mirfak 绘制列表(Game::tick 提交 RenderService 用).
    [[nodiscard]] mirfak::ui::UIDrawList& mirfakList() noexcept { return Out; }

private:
    mirfak::ui::UIRenderer* Ui{nullptr};
    mirfak::ui::UIDrawList Out;
    std::unordered_map<uint64_t, uint32_t> TextureSlots;   // caelum 句柄 → mirfak 槽位
    uint64_t NextHandle{1};
    caelum::ui::Size LogicalSize{};
};

} // namespace pictor
