// CaelumMirfakBackend.hpp — caelum::ui::IUIRenderer 的 mirfak 实现(W1 两跳).
//
// 职责: caelum 绘制列表 → RUIElement 流 + 直通几何 → endFrame 内
//   MergeToDrawList → mirfak UIDrawList(与旧直译逐字节一致); 纹理协议
//   (caelum TextureHandle → UIRenderer 槽位)不变. 提交契约:
//   * UIModule::tick 内 caelum Root.frame() 驱动 begin/submit/end;
//   * Game::tick 经 mirfakList() 取本帧列表拷贝进帧包投递 RenderService
//     (W4: 渲染线程消费拷贝; 未变更帧复用 GPU 缓冲);
//   * 任务书 W1 消费点的二选一取"改动最小"路径: MergeToDrawList 在本适配层
//     endFrame 内调用(注释说明), SceneRenderGraph/RenderService/UIRenderer
//     录制代码零改动.
// 线程契约: 主线程产出(UI/逻辑线程); 渲染线程经帧包拷贝消费(W4)——
//   本类列表不再被渲染线程直接引用.
// 生命周期: RUIFrame 的 span 指向本类帧内 vector(见 RuFrame.hpp 约定),
//   有效期至下一次 canBeginFrame 清空前.

#pragma once

#include <caelum/IRenderer.hpp>

#include <mirfak/ui/RuFrame.hpp>

#include <unordered_map>
#include <vector>

namespace pictor::mirfak::ui {
class UIRenderer;
}

namespace pictor {

class CaelumMirfakBackend final : public caelum::ui::IUIRenderer {
public:
    explicit CaelumMirfakBackend(mirfak::ui::UIRenderer& UIRenderer);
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

    // 本帧 mirfak 绘制列表(Game::tick 提交 RenderService 用; endFrame 合并产出).
    [[nodiscard]] mirfak::ui::UIDrawList& mirfakList() noexcept { return Out; }

    // 设备重建重绑定(评审 P1-1 遗留接线): tryRecoverDevice 后旧 UIRenderer
    // 已随旧渲染服务释放, 本方法换成新渲染器的引用并**清空** handle→slot
    // 映射(新渲染器槽位表全新; 旧句柄作废, 后续 destroyTexture 自动 no-op,
    // 由 UISubsystem::onDeviceRecovered 驱动 caelum 侧纹理重注册).
    void rebind(mirfak::ui::UIRenderer& NewRenderer) noexcept;

private:
    mirfak::ui::UIRenderer* Renderer{nullptr};
    mirfak::ui::UIDrawList Out;                          // 合并输出(Game::tick 提交用)
    mirfak::ui::RUIFrame Frame;                          // 本帧快照(endFrame 填充)
    std::vector<mirfak::ui::RUIElement> Elements;        // 元素流(帧内持有, Frame span 指向)
    std::vector<mirfak::ui::RUIBatch> Batches;           // 批次描述(帧内持有)
    std::vector<mirfak::ui::RUIBatch> MergeBatches;      // 元素模式合并产物(本适配层恒走直通, 仅为接口)
    std::vector<mirfak::ui::UIVertex> RawVertices;       // 直通顶点(帧内持有)
    std::vector<uint32_t> RawIndices;                    // 直通索引(帧内持有)
    std::unordered_map<uint64_t, uint32_t> TextureSlots; // caelum 句柄 → mirfak 槽位
    uint64_t NextHandle{1};
    uint32_t FrameNumber{0};
    uint16_t NextSortKey{0};
    caelum::ui::Size LogicalSize{};
};

} // namespace pictor
