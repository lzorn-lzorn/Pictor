// CaelumMirfakBackend.cpp — 绘制列表平移 + 纹理槽位管理.

#include <engine/ui/CaelumMirfakBackend.hpp>

#include <mirfak/ui/UIRenderer.hpp>

#include <algorithm>

namespace pictor {

CaelumMirfakBackend::CaelumMirfakBackend(mirfak::ui::UIRenderer& UiRenderer) : Ui(&UiRenderer) {}

CaelumMirfakBackend::~CaelumMirfakBackend() {
    for (auto const& [Handle, Slot] : TextureSlots) {
        Ui->unregisterTexture(Slot);
    }
}

bool CaelumMirfakBackend::canBeginFrame(caelum::ui::UIFrameInfo const& Frame) {
    LogicalSize = Frame.LogicalSize;
    Out.clear();   // 保留容量(帧间复用, 稳态零分配)
    return true;
}

void CaelumMirfakBackend::submitDrawList(caelum::ui::UIDrawList const& DrawList, bool ReuseBuffers) {
    // 顶点布局对齐(UIVertex = 位置/UV/色, 32B), 直接平移.
    size_t const VertexBase = Out.Vertices.size();
    Out.Vertices.reserve(VertexBase + DrawList.Vertices.size());
    for (caelum::ui::UIVertex const& V : DrawList.Vertices) {
        Out.Vertices.push_back({ V.Position.x(), V.Position.y(),
                                 V.UV.x(), V.UV.y(),
                                 V.Tint.r(), V.Tint.g(), V.Tint.b(), V.Tint.a() });
    }
    size_t const IndexBase = Out.Indices.size();
    Out.Indices.reserve(IndexBase + DrawList.Indices.size());
    for (uint32_t I : DrawList.Indices) {
        Out.Indices.push_back(static_cast<uint32_t>(VertexBase) + I);
    }
    for (caelum::ui::UIDrawBatch const& Batch : DrawList.Batches) {
        mirfak::ui::UIDrawCommand Command;
        Command.FirstIndex  = static_cast<uint32_t>(IndexBase) + Batch.FirstIndex;
        Command.IndexCount  = Batch.IndexCount;
        // 顶点范围: 扫描本批次索引的最小/最大顶点(供 prepare 推导命令矩形,
        // 着色器以该矩形做圆角 SDF 覆盖判定 —— 缺失即整批被 discard).
        uint32_t MinV = 0xFFFFFFFFu, MaxV = 0;
        uint32_t const End = Batch.FirstIndex + Batch.IndexCount;
        for (uint32_t I = Batch.FirstIndex; I < End && I < DrawList.Indices.size(); ++I) {
            MinV = std::min(MinV, DrawList.Indices[I]);
            MaxV = std::max(MaxV, DrawList.Indices[I]);
        }
        if (MinV <= MaxV) {
            Command.FirstVertex = MinV;
            Command.VertexCount = MaxV - MinV + 1;
        }
        Command.TextureSlot = 0;
        if (Batch.Texture.Value) {
            auto const It = TextureSlots.find(Batch.Texture.Value);
            Command.TextureSlot = (It != TextureSlots.end()) ? It->second : 0;
        }
        Command.Textured = Command.TextureSlot != 0;
        if (Batch.Clip) {
            Command.Clip = mirfak::ui::Rect{ Batch.Clip->X, Batch.Clip->Y,
                                             Batch.Clip->W, Batch.Clip->H };
        }
        Out.Commands.push_back(Command);
    }
    Out.Changed = !ReuseBuffers;   // 保留模式: 未失效帧复用 GPU 缓冲
}

void CaelumMirfakBackend::endFrame() {}

caelum::ui::TextureHandle CaelumMirfakBackend::createTexture(caelum::ui::UITextureData const& Data) {
    uint32_t const Slot = Ui->registerTexture(Data.Width, Data.Height, Data.Pixels);
    if (Slot == 0) {
        return {};
    }
    caelum::ui::TextureHandle const Handle{ NextHandle++ };
    TextureSlots.emplace(Handle.Value, Slot);
    return Handle;
}

void CaelumMirfakBackend::updateTexture(caelum::ui::TextureHandle Texture,
                                        caelum::ui::UITextureUpdate const& Update) {
    auto const It = TextureSlots.find(Texture.Value);
    if (It == TextureSlots.end()) {
        return;
    }
    Ui->updateTextureRegion(It->second, Update.X, Update.Y, Update.Width, Update.Height,
                            Update.Pixels);
}

void CaelumMirfakBackend::destroyTexture(caelum::ui::TextureHandle Texture) {
    auto const It = TextureSlots.find(Texture.Value);
    if (It == TextureSlots.end()) {
        return;
    }
    Ui->unregisterTexture(It->second);
    TextureSlots.erase(It);
}

} // namespace pictor
