// ============================================================================
// RuFrame.cpp — 帧快照 → UIDrawList 合并(两跳中的第二跳)
// ============================================================================
//
// MergeToDrawList 两种模式:
//   * 直通模式(Frame.Batches 非空, caelum 适配层路径): 批次描述携带直译
//     几何区间(顶点/索引已按旧直译语义平移进 RawVertices/RawIndices),
//     逐条还原为 UIDrawCommand —— 与原 CaelumMirfakBackend 直译逐字节一致,
//     是"像素不变"约束的兑现(元素格式无法表达网格粒度几何, 见 RuFrame.hpp
//     偏差②).
//   * 元素模式(纯元素流): 按合并键 (Layer, Prim, TextureSlot, ShaderId,
//     混合模式, ClipRect, CornerRadius) 把连续同键元素归并为一条命令,
//     每个元素贡献 pushRect 同款 4 顶点 + 6 索引; 批次描述经 OutBatches 传出.
// 两种模式都把 Out 先清空(保留容量)再填充; Out.Changed = Frame.Changed,
// 保留模式(Changed=false)复用上帧 GPU 缓冲的语义沿用.

#include <mirfak/ui/RuFrame.hpp>

#include <optional>

namespace pictor::mirfak::ui {

namespace {

    // ==== 元素合并键 ======================================================
    // 同键元素可拼进同一命令且不改变任何像素: 命令级状态(纹理/裁剪/圆角
    // SDF)全部一致, 顶点序 = 元素序. 任务书 spec 的键 (Layer, TextureSlot,
    // ShaderId, 混合模式, ClipRect) 之外补 Prim 与 CornerRadius —— 二者决定
    // 同一命令内的纹理开关与圆角 SDF 语义, 缺省会改变像素.
    struct MergeKey
    {
        uint8_t Layer{0};
        EUIPrim Prim{EUIPrim::Rect};
        uint8_t Blend{0};
        uint32_t TextureSlot{0};
        uint32_t ShaderId{0};
        float CornerRadius{0};
        Rect ClipRect{};

        friend bool operator==(MergeKey const& Left, MergeKey const& Right) noexcept
        {
            return Left.Layer == Right.Layer && Left.Prim == Right.Prim &&
                   Left.Blend == Right.Blend && Left.TextureSlot == Right.TextureSlot &&
                   Left.ShaderId == Right.ShaderId && Left.CornerRadius == Right.CornerRadius &&
                   Left.ClipRect.X == Right.ClipRect.X && Left.ClipRect.Y == Right.ClipRect.Y &&
                   Left.ClipRect.Width == Right.ClipRect.Width &&
                   Left.ClipRect.Height == Right.ClipRect.Height;
        }
    };

    /** @brief 元素的有效纹理槽(实心 Rect 恒 0 = 白图, 与旧直译一致). */
    [[nodiscard]] uint32_t elementTextureSlot(RUIElement const& Element) noexcept
    {
        return Element.Prim == EUIPrim::TexturedRect ? Element.PrimData.Image.TextureSlot : 0;
    }

    /** @brief 元素裁剪 → 命令 Clip(Width<0 = 不裁剪哨兵 → nullopt). */
    [[nodiscard]] std::optional<Rect> commandClip(Rect const& ClipRect) noexcept
    {
        if (ClipRect.Width < 0.0f) {
            return std::nullopt;
        }
        return ClipRect;
    }

    // ==== 直通模式: 批次描述 → 命令(与原直译逐字节一致) ====================
    void mergeBatches(RUIFrame const& Frame, UIDrawList& Out)
    {
        // 顶点/索引已在适配层按旧直译语义平移, 原样进入最终列表(保留容量).
        Out.Vertices.assign(Frame.RawVertices.begin(), Frame.RawVertices.end());
        Out.Indices.assign(Frame.RawIndices.begin(), Frame.RawIndices.end());
        for (RUIBatch const& Batch : Frame.Batches) {
            if (Batch.IndexCount == 0) {
                continue;   // 空批(不会由适配层产生, 防御性跳过)
            }
            UIDrawCommand Command{};
            Command.FirstVertex = Batch.FirstVertex;
            Command.VertexCount = Batch.VertexCount;
            Command.FirstIndex  = Batch.FirstIndex;
            Command.IndexCount  = Batch.IndexCount;
            Command.TextureSlot = Batch.TextureSlot;
            Command.Textured    = Command.TextureSlot != 0;
            Command.ShaderId    = Batch.ShaderId;
            Command.CornerRadius = 0;
            // 裁剪取批内首元素(适配层一批一元素; 同批元素共享同一裁剪).
            if (Batch.ElementCount > 0 && Batch.FirstElement < Frame.Elements.size()) {
                Command.Clip = commandClip(Frame.Elements[Batch.FirstElement].ClipRect);
            }
            Out.Commands.push_back(Command);
        }
    }

    // ==== 元素模式: 元素流 → 顶点/索引 + 命令 + 批次 ========================
    void mergeElements(RUIFrame const& Frame, std::vector<RUIBatch>& OutBatches, UIDrawList& Out)
    {
        OutBatches.clear();
        bool HaveCommand = false;
        MergeKey CurrentKey{};
        uint32_t RunFirstElement = 0;
        uint32_t RunCount = 0;
        UIDrawCommand Command{};

        for (uint32_t ElementIndex = 0; ElementIndex < Frame.Elements.size(); ++ElementIndex) {
            RUIElement const& Element = Frame.Elements[ElementIndex];
            if (Element.Prim != EUIPrim::Rect && Element.Prim != EUIPrim::TexturedRect) {
                continue;   // Text/NinePatch/PushClip/PopClip 本次不产生(占位), 跳过
            }
            MergeKey const Key{ Element.Layer, Element.Prim, 0, elementTextureSlot(Element), 0,
                                Element.CornerRadius, Element.ClipRect };
            if (!HaveCommand || !(Key == CurrentKey)) {
                // 上一合并段收口
                if (HaveCommand) {
                    Out.Commands.push_back(Command);
                    OutBatches.push_back(RUIBatch{ CurrentKey.Layer, CurrentKey.Blend, 0,
                                                   CurrentKey.TextureSlot, CurrentKey.ShaderId,
                                                   RunFirstElement, RunCount,
                                                   Command.FirstVertex, Command.VertexCount,
                                                   Command.FirstIndex, Command.IndexCount });
                }
                // 新命令段
                Command = UIDrawCommand{};
                Command.FirstVertex = static_cast<uint32_t>(Out.Vertices.size());
                Command.FirstIndex  = static_cast<uint32_t>(Out.Indices.size());
                Command.Clip = commandClip(Element.ClipRect);
                Command.TextureSlot = Key.TextureSlot;
                Command.Textured = Element.Prim == EUIPrim::TexturedRect && Key.TextureSlot != 0;
                Command.ShaderId = Key.ShaderId;
                Command.CornerRadius = Key.CornerRadius;
                CurrentKey = Key;
                RunFirstElement = ElementIndex;
                RunCount = 0;
                HaveCommand = true;
            }

            // 4 顶点(pushRect 同款几何): TL/TR/BR/BL, UV 取 U0V0U1V1, 同色.
            // 评审修复: 仅 TexturedRect 读 Image 联合成员; 实心 Rect 的 UV 恒
            // (0,0)-(1,1) —— 读未激活 union 成员是 UB(此前无差别读 Image)。
            Rect const& R = Element.LocalRect;
            float U0 = 0.0f, V0 = 0.0f, U1 = 1.0f, V1 = 1.0f;
            if (Element.Prim == EUIPrim::TexturedRect) {
                U0 = Element.PrimData.Image.U0;
                V0 = Element.PrimData.Image.V0;
                U1 = Element.PrimData.Image.U1;
                V1 = Element.PrimData.Image.V1;
            }
            infra::LinearColor4D const& C = Element.Color;
            Out.Vertices.push_back(UIVertex{ R.X, R.Y, U0, V0, C.r(), C.g(), C.b(), C.a() });
            Out.Vertices.push_back(UIVertex{ R.right(), R.Y, U1, V0, C.r(), C.g(), C.b(), C.a() });
            Out.Vertices.push_back(UIVertex{ R.right(), R.bottom(), U1, V1, C.r(), C.g(), C.b(), C.a() });
            Out.Vertices.push_back(UIVertex{ R.X, R.bottom(), U0, V1, C.r(), C.g(), C.b(), C.a() });
            // 6 索引: (0,1,2) (0,2,3), 绝对索引(PushRect 生成, VertexOffset=0 约定)
            uint32_t const Base = Command.FirstVertex + 4 * RunCount;
            Out.Indices.push_back(Base + 0);
            Out.Indices.push_back(Base + 1);
            Out.Indices.push_back(Base + 2);
            Out.Indices.push_back(Base + 0);
            Out.Indices.push_back(Base + 2);
            Out.Indices.push_back(Base + 3);
            Command.VertexCount += 4;
            Command.IndexCount += 6;
            ++RunCount;
        }
        if (HaveCommand) {
            Out.Commands.push_back(Command);
            OutBatches.push_back(RUIBatch{ CurrentKey.Layer, CurrentKey.Blend, 0,
                                           CurrentKey.TextureSlot, CurrentKey.ShaderId,
                                           RunFirstElement, RunCount,
                                           Command.FirstVertex, Command.VertexCount,
                                           Command.FirstIndex, Command.IndexCount });
        }
    }

} // namespace

// ==== 对外入口 =============================================================

void MergeToDrawList(RUIFrame const& Frame, std::vector<RUIBatch>& OutBatches, UIDrawList& Out)
{
    Out.clear();   // 清空但保留容量(帧间复用, 稳态零分配)
    if (!Frame.Batches.empty()) {
        mergeBatches(Frame, Out);              // 直通模式(适配层路径, 逐字节还原)
    } else {
        mergeElements(Frame, OutBatches, Out); // 元素模式(纯元素流重建)
    }
    Out.Changed = Frame.Changed;   // 保留模式语义沿用(Changed=false 复用 GPU 缓冲)
}

void fillBatchIds(std::span<RUIElement> Elements, std::span<RUIBatch const> Batches) noexcept
{
    for (size_t BatchIndex = 0; BatchIndex < Batches.size(); ++BatchIndex) {
        RUIBatch const& Batch = Batches[BatchIndex];
        // 评审修复: 加法形式 Batch.FirstElement + Batch.ElementCount 会 32 位
        // 溢出回绕(畸形批次下条件恒假/跳区间)—— 改写为余量递减, 无溢出。
        uint32_t Remaining = Batch.ElementCount;
        for (uint32_t ElementIndex = Batch.FirstElement;
             Remaining > 0 && ElementIndex < Elements.size();
             ++ElementIndex, --Remaining) {
            Elements[ElementIndex].BatchId = static_cast<uint32_t>(BatchIndex);
        }
    }
}

} // namespace pictor::mirfak::ui
