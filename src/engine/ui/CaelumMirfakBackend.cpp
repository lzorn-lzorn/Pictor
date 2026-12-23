// CaelumMirfakBackend.cpp — caelum 批次 → 元素流 + 直通几何 → MergeToDrawList.
//
// 两跳(任务书 W1): 不再直产 UIDrawList ——
//   submitDrawList: 顶点/索引直通平移(与旧直译逐字节一致) + 每批一个
//     RUIElement(排序/合并/身份元数据: Owner=批号占位句柄, Layer=0,
//     SortKey=批序号, ClipRect=平移后的裁剪矩形(Width<0=不裁剪哨兵),
//     Color=批内首顶点调制色(元数据; 原始每顶点色在直通顶点里),
//     TextureSlot 经现有 TextureSlots 映射) + RUIBatch 描述(直通几何区间).
//   endFrame: 元素按 (Layer, SortKey) 稳定排序 → 填充 RUIFrame →
//     MergeToDrawList(Frame, MergeBatches, Out) → fillBatchIds 回填 BatchId.
// 像素不变论证: 直通模式输出与原直译同顶点序/同索引/同命令(见 RuFrame.hpp
//   偏差② 与 RuFrame.cpp 直通模式注释); 渲染侧(SceneRenderGraph/RenderService/
//   UIRenderer)零改动 —— 任务书"消费点"二选一取改动最小路径(适配层内合并).

#include <engine/ui/CaelumMirfakBackend.hpp>

#include <mirfak/ui/UIRenderer.hpp>

#include <algorithm>

namespace pictor {

CaelumMirfakBackend::CaelumMirfakBackend(mirfak::ui::UIRenderer& UIRenderer) : Renderer(&UIRenderer) {}

CaelumMirfakBackend::~CaelumMirfakBackend() {
    for (auto const& [Handle, Slot] : TextureSlots) {
        Renderer->unregisterTexture(Slot);
    }
}

bool CaelumMirfakBackend::canBeginFrame(caelum::ui::UIFrameInfo const& FrameInfo) {
    LogicalSize = FrameInfo.LogicalSize;
    // 帧内缓冲清空但保留容量(帧间复用, 稳态零分配); 快照重置(Changed=true).
    Elements.clear();
    Batches.clear();
    MergeBatches.clear();
    RawVertices.clear();
    RawIndices.clear();
    Out.clear();
    Frame = {};
    NextSortKey = 0;
    return true;
}

void CaelumMirfakBackend::submitDrawList(caelum::ui::UIDrawList const& DrawList, bool ReuseBuffers) {
    // ---- ① 顶点/索引直通平移(与原直译逐字节一致; UIVertex 布局对齐) ----
    size_t const VertexBase = RawVertices.size();
    RawVertices.reserve(VertexBase + DrawList.Vertices.size());
    for (caelum::ui::UIVertex const& V : DrawList.Vertices) {
        RawVertices.push_back({ V.Position.x(), V.Position.y(),
                                V.UV.x(), V.UV.y(),
                                V.Tint.r(), V.Tint.g(), V.Tint.b(), V.Tint.a() });
    }
    size_t const IndexBase = RawIndices.size();
    RawIndices.reserve(IndexBase + DrawList.Indices.size());
    for (uint32_t I : DrawList.Indices) {
        RawIndices.push_back(static_cast<uint32_t>(VertexBase) + I);
    }

    // ---- ② 批次 → 元素(身份/排序/合并元数据) + 批次描述(直通几何区间) ----
    for (size_t BatchIndex = 0; BatchIndex < DrawList.Batches.size(); ++BatchIndex) {
        caelum::ui::UIDrawBatch const& Batch = DrawList.Batches[BatchIndex];

        uint32_t TextureSlot = 0;
        if (Batch.Texture.Value) {
            auto const It = TextureSlots.find(Batch.Texture.Value);
            TextureSlot = (It != TextureSlots.end()) ? It->second : 0;
        }

        // 顶点范围扫描(与旧直译一致: 索引区间 Min/Max —— prepare 以该范围
        // 推导命令矩形, 着色器圆角 SDF 覆盖判定依赖; 缺失即整批被 discard).
        uint32_t MinV = 0xFFFFFFFFu, MaxV = 0;
        uint32_t const End = Batch.FirstIndex + Batch.IndexCount;
        for (uint32_t I = Batch.FirstIndex; I < End && I < DrawList.Indices.size(); ++I) {
            MinV = std::min(MinV, DrawList.Indices[I]);
            MaxV = std::max(MaxV, DrawList.Indices[I]);
        }

        // 评审 P1-3: 空/越界批次直接跳过 —— 旧实现仍产出元素且
        // VertexCount=0, 渲染侧 CommandRects 保持 {0,0,0,0}, 除原点外全部
        // discard → 整命令消失.
        if (MinV > MaxV || MaxV >= DrawList.Vertices.size()) {
            continue;
        }

        mirfak::ui::RUIElement Element{};
        Element.Prim = Batch.Texture.Value ? mirfak::ui::EUIPrim::TexturedRect
                                           : mirfak::ui::EUIPrim::Rect;
        Element.Layer = 0;   // caelum 无面板层
        Element.SortKey = static_cast<uint16_t>(NextSortKey++);   // 批序号(层内画家序)
        Element.Owner = mirfak::ui::WidgetRef{ Element.SortKey, 0 };   // 批号占位句柄
        {
            float MinX = DrawList.Vertices[MinV].Position.x();
            float MinY = DrawList.Vertices[MinV].Position.y();
            float MaxX = MinX, MaxY = MinY;
            for (uint32_t I = MinV + 1; I <= MaxV; ++I) {
                MinX = std::min(MinX, DrawList.Vertices[I].Position.x());
                MinY = std::min(MinY, DrawList.Vertices[I].Position.y());
                MaxX = std::max(MaxX, DrawList.Vertices[I].Position.x());
                MaxY = std::max(MaxY, DrawList.Vertices[I].Position.y());
            }
            Element.LocalRect = { MinX, MinY, MaxX - MinX, MaxY - MinY };   // 批 AABB(元数据)
            // 调制色: caelum 提交时已是终值(透明度已累乘), 直写首顶点色作
            // 批元数据(原始每顶点色保留在直通顶点里, 像素不受影响).
            Element.Color = infra::LinearColor4D{ DrawList.Vertices[MinV].Tint.r(),
                                                  DrawList.Vertices[MinV].Tint.g(),
                                                  DrawList.Vertices[MinV].Tint.b(),
                                                  DrawList.Vertices[MinV].Tint.a() };
        }
        Element.ClipRect = Batch.Clip
            ? mirfak::ui::Rect{ Batch.Clip->X, Batch.Clip->Y, Batch.Clip->W, Batch.Clip->H }
            : mirfak::ui::Rect{ 0.0f, 0.0f, -1.0f, -1.0f };   // Width<0 = 不裁剪哨兵
        Element.PrimData.Image.TextureSlot = TextureSlot;      // UV 为元数据占位(0)
        Elements.push_back(Element);

        // 批次描述(直通几何区间; 合并时逐字节还原为命令).
        mirfak::ui::RUIBatch OutBatch{};
        OutBatch.TextureSlot = TextureSlot;
        OutBatch.FirstElement = static_cast<uint32_t>(Elements.size() - 1);
        OutBatch.ElementCount = 1;
        OutBatch.FirstIndex = static_cast<uint32_t>(IndexBase) + Batch.FirstIndex;
        OutBatch.IndexCount = Batch.IndexCount;
        // 评审修复: MinV 是"本列表内"的首顶点, 而最终列表(mergeBatches 直通)
        // 的顶点是全帧累积(RawVertices 跨多次 submitDrawList 拼接) —— 必须加
        // 本列表的顶点基偏移, 否则多列表帧的命令顶点区间读错 → 圆角 SDF 矩形
        // 错位/命令消失(当前单列表不触发, 潜伏缺陷)。
        OutBatch.FirstVertex = static_cast<uint32_t>(VertexBase) + MinV;
        OutBatch.VertexCount = MaxV - MinV + 1;
        Batches.push_back(OutBatch);
    }
    Frame.Changed = !ReuseBuffers;   // 保留模式: 未失效帧复用 GPU 缓冲
}

void CaelumMirfakBackend::endFrame() {
    // ① 元素按 (Layer, SortKey) 稳定排序(契约; 输入已按批序升序, 排序恒等).
    std::stable_sort(Elements.begin(), Elements.end(),
                     [](mirfak::ui::RUIElement const& Left, mirfak::ui::RUIElement const& Right) {
                         return Left.Layer != Right.Layer ? Left.Layer < Right.Layer
                                                          : Left.SortKey < Right.SortKey;
                     });
    // ② 填充帧快照(span 指向本类帧内缓冲, 生命周期见 RuFrame.hpp/本类头文件).
    Frame.FrameNumber = ++FrameNumber;
    Frame.Elements = std::span<mirfak::ui::RUIElement const>(Elements);
    Frame.Batches = std::span<mirfak::ui::RUIBatch const>(Batches);
    Frame.RawVertices = std::span<mirfak::ui::UIVertex const>(RawVertices);
    Frame.RawIndices = std::span<uint32_t const>(RawIndices);
    Frame.Mirror = nullptr;   // RWidgetMirror 本次不实现
    // ③ 合并(任务书 W1 "消费点"二选一取改动最小路径: 适配层内合并,
    //    渲染侧 SceneRenderGraph/RenderService/UIRenderer 录制代码零改动).
    mirfak::ui::MergeToDrawList(Frame, MergeBatches, Out);
    // ④ 回填元素 BatchId(Frame.Elements 为 const span, 由持有端回填, 见偏差④).
    mirfak::ui::fillBatchIds(std::span<mirfak::ui::RUIElement>(Elements), Batches);
}

void CaelumMirfakBackend::rebind(mirfak::ui::UIRenderer& NewRenderer) noexcept
{
    Renderer = &NewRenderer;
    // 旧槽位映射全部作废(旧渲染器已释放; 新槽位表全新, 复用旧 slot id 的
    // 新纹理不得与旧句柄错位 —— 评审 P1-1 遗留). 后续 destroyTexture 查无
    // 此句柄 → no-op, 不会误删新渲染器的同名槽位.
    TextureSlots.clear();
}

caelum::ui::TextureHandle CaelumMirfakBackend::createTexture(caelum::ui::UITextureData const& Data) {
    uint32_t const Slot = Renderer->registerTexture(Data.Width, Data.Height, Data.Pixels);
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
    Renderer->updateTextureRegion(It->second, Update.X, Update.Y, Update.Width, Update.Height,
                            Update.Pixels);
}

void CaelumMirfakBackend::destroyTexture(caelum::ui::TextureHandle Texture) {
    auto const It = TextureSlots.find(Texture.Value);
    if (It == TextureSlots.end()) {
        return;
    }
    Renderer->unregisterTexture(It->second);
    TextureSlots.erase(It);
}

} // namespace pictor
