// ============================================================================
// UiMergeTests.cpp — RuFrame::MergeToDrawList / fillBatchIds 单测(纯 CPU)
// ============================================================================
//
// 覆盖:
//   元素模式合并: 同键连续元素归并进同一命令、键切换分段、实心 Rect 不读
//     union 的 Image 成员(UB 修复后 UV 恒 (0,0)-(1,1))、TexturedRect 取
//     U0V0U1V1 与纹理槽;
//   直通模式: 批次描述携带的几何区间逐字节还原为命令;
//   Changed 透传(Frame.Changed → Out.Changed);
//   fillBatchIds: 正常回填与畸形批次(ElementCount 溢出)的减法形式防御。
//
// 链接依赖: MirfakUI 的 RuFrame.cpp(仅 UI 数据结构, 无 GPU)。

#include "TestHarness.hpp"

#include <mirfak/ui/RuFrame.hpp>

#include <cstdint>
#include <vector>

using namespace pictor::mirfak::ui;

namespace {

[[nodiscard]] RUIElement makeRect(float X, float Y, float W, float H,
                                  float ClipX, float ClipY, float ClipW, float ClipH,
                                  float Radius = 0.0f)
{
    RUIElement Element{};
    Element.Prim       = EUIPrim::Rect;
    Element.Layer      = 0;
    Element.LocalRect  = { X, Y, W, H };
    Element.ClipRect   = { ClipX, ClipY, ClipW, ClipH };
    Element.Color      = infra::LinearColor4D{ 1.0f, 1.0f, 1.0f, 1.0f };
    Element.CornerRadius = Radius;
    return Element;
}

} // namespace

// ============================================================================
// 元素模式
// ============================================================================

TEST_CASE(MergeElementsProducesPushRectGeometry)
{
    // 两个不同裁剪的 Rect → 2 条命令, 8 顶点 + 12 索引。
    std::vector<RUIElement> Elements{
        makeRect(0.0f, 0.0f, 10.0f, 10.0f, 0.0f, 0.0f, 10.0f, 10.0f),
        makeRect(20.0f, 0.0f, 5.0f, 5.0f, 20.0f, 0.0f, 5.0f, 5.0f),
    };
    RUIFrame Frame;
    Frame.Elements = Elements;
    Frame.Changed  = true;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);

    CHECK_EQ(Out.Vertices.size(), 8u);
    CHECK_EQ(Out.Indices.size(), 12u);
    CHECK_EQ(Out.Commands.size(), 2u);
    CHECK_EQ(OutBatches.size(), 2u);
    CHECK(Out.Changed);

    // 第 1 条命令: 4 顶点(pushRect 同款), 索引 (0,1,2)(0,2,3)。
    CHECK_EQ(Out.Commands[0].FirstVertex, 0u);
    CHECK_EQ(Out.Commands[0].VertexCount, 4u);
    CHECK_EQ(Out.Commands[0].FirstIndex, 0u);
    CHECK_EQ(Out.Commands[0].IndexCount, 6u);
    CHECK(Out.Commands[0].Clip.has_value());
    // 第 2 条命令: 基偏移 4 顶点/6 索引。
    CHECK_EQ(Out.Commands[1].FirstVertex, 4u);
    CHECK_EQ(Out.Commands[1].FirstIndex, 6u);
    CHECK_EQ(Out.Indices[6 + 0], 4u);
    CHECK_EQ(Out.Indices[6 + 2], 6u);
    CHECK_EQ(Out.Indices[6 + 5], 7u);
}

TEST_CASE(MergeElementsSameKeyMergedIntoSingleCommand)
{
    // 同键(层/图元/纹理槽/圆角/裁剪一致)→ 归并进同一命令。
    std::vector<RUIElement> Elements{
        makeRect(0.0f, 0.0f, 10.0f, 10.0f, 0.0f, 0.0f, 100.0f, 100.0f),
        makeRect(10.0f, 10.0f, 10.0f, 10.0f, 0.0f, 0.0f, 100.0f, 100.0f),
    };
    RUIFrame Frame;
    Frame.Elements = Elements;
    Frame.Changed  = false;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);

    CHECK_EQ(Out.Commands.size(), 1u);
    CHECK_EQ(Out.Commands[0].VertexCount, 8u);
    CHECK_EQ(Out.Commands[0].IndexCount, 12u);
    CHECK_EQ(OutBatches.size(), 1u);
    CHECK_EQ(OutBatches[0].ElementCount, 2u);
    CHECK(!Out.Changed);   // Changed 透传
}

TEST_CASE(MergeTexturedRectUsesImageUvsOnlyForTexturedPrim)
{
    // 修复 UB: 实心 Rect 不读 union 的 Image 成员 → UV 恒 (0,0)-(1,1);
    // TexturedRect 读 U0V0U1V1 且命令 Textured=true。
    RUIElement Solid = makeRect(0.0f, 0.0f, 4.0f, 4.0f, 0.0f, 0.0f, 4.0f, 4.0f);
    RUIElement Tex{};
    Tex.Prim      = EUIPrim::TexturedRect;
    Tex.Layer     = 0;
    Tex.LocalRect = { 4.0f, 0.0f, 4.0f, 4.0f };
    Tex.ClipRect  = { 0.0f, 0.0f, 8.0f, 4.0f };
    Tex.Color     = infra::LinearColor4D{ 1.0f, 1.0f, 1.0f, 1.0f };
    Tex.PrimData.Image.TextureSlot = 3;
    Tex.PrimData.Image.U0 = 0.25f; Tex.PrimData.Image.V0 = 0.5f;
    Tex.PrimData.Image.U1 = 0.75f; Tex.PrimData.Image.V1 = 1.0f;

    // 注意: RUIFrame::Elements 是 span —— 必须指向活过 MergeToDrawList 的
    // 命名对象, 不能赋临时 vector(悬垂 span 是测试侧 UB)。
    std::vector<RUIElement> Elements{ Solid, Tex };
    RUIFrame Frame;
    Frame.Elements = Elements;
    Frame.Changed  = true;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);

    // 不同 Prim → 不同键 → 2 条命令。
    CHECK_EQ(Out.Commands.size(), 2u);
    // 实心 Rect 顶点 UV = 全幅。
    CHECK_EQ(Out.Vertices[0].U, 0.0f);
    CHECK_EQ(Out.Vertices[0].V, 0.0f);
    CHECK_EQ(Out.Vertices[2].U, 1.0f);
    CHECK_EQ(Out.Vertices[2].V, 1.0f);
    CHECK(!Out.Commands[0].Textured);
    // TexturedRect 顶点 UV = U0V0U1V1, 纹理槽 3。
    CHECK_EQ(Out.Vertices[4].U, 0.25f);
    CHECK_EQ(Out.Vertices[4].V, 0.5f);
    CHECK_EQ(Out.Vertices[6].U, 0.75f);
    CHECK_EQ(Out.Vertices[6].V, 1.0f);
    CHECK(Out.Commands[1].Textured);
    CHECK_EQ(Out.Commands[1].TextureSlot, 3u);
    CHECK_EQ(OutBatches[1].TextureSlot, 3u);
}

TEST_CASE(MergeSkipUnsupportedPrims)
{
    // Text/NinePatch/PushClip/PopClip 本次不产生 → 跳过; 仅 Rect 进入输出。
    RUIElement Text{};
    Text.Prim = EUIPrim::Text;
    Text.LocalRect = { 0.0f, 0.0f, 10.0f, 10.0f };
    Text.ClipRect = { 0.0f, 0.0f, 10.0f, 10.0f };
    RUIElement Rect = makeRect(0.0f, 0.0f, 4.0f, 4.0f, 0.0f, 0.0f, 4.0f, 4.0f);
    std::vector<RUIElement> Elements{ Text, Rect };   // 命名对象: span 悬垂防御
    RUIFrame Frame;
    Frame.Elements = Elements;
    Frame.Changed  = true;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);

    CHECK_EQ(Out.Commands.size(), 1u);
    CHECK_EQ(Out.Vertices.size(), 4u);
}

// ============================================================================
// 直通模式
// ============================================================================

TEST_CASE(MergePassThroughBatchesByteExact)
{
    // 直通模式: Batches 非空 → 顶点/索引原样进入, 命令按批次描述逐条还原。
    std::vector<UIVertex> Vertices{
        { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f },
        { 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f },
        { 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f },
        { 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
    };
    std::vector<uint32_t> Indices{ 0, 1, 2, 0, 2, 3 };
    RUIBatch Batch{};
    Batch.TextureSlot = 2;
    Batch.ShaderId    = 7;
    Batch.FirstElement = 0;
    Batch.ElementCount = 1;
    Batch.FirstVertex = 0;
    Batch.VertexCount = 4;
    Batch.FirstIndex  = 0;
    Batch.IndexCount  = 6;

    RUIElement ClipOwner = makeRect(0.0f, 0.0f, 4.0f, 4.0f, 2.0f, 2.0f, 8.0f, 8.0f);
    std::vector<RUIElement> Elements{ ClipOwner };     // 命名对象: span 悬垂防御
    std::vector<RUIBatch> Batches{ Batch };
    RUIFrame Frame;
    Frame.Elements     = Elements;
    Frame.Batches      = Batches;
    Frame.RawVertices  = Vertices;
    Frame.RawIndices   = Indices;
    Frame.Changed      = false;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);

    CHECK_EQ(Out.Vertices.size(), 4u);
    CHECK_EQ(Out.Indices.size(), 6u);
    CHECK_EQ(Out.Commands.size(), 1u);
    CHECK_EQ(Out.Commands[0].FirstVertex, 0u);
    CHECK_EQ(Out.Commands[0].VertexCount, 4u);
    CHECK_EQ(Out.Commands[0].FirstIndex, 0u);
    CHECK_EQ(Out.Commands[0].IndexCount, 6u);
    CHECK_EQ(Out.Commands[0].TextureSlot, 2u);
    CHECK(Out.Commands[0].Textured);
    CHECK_EQ(Out.Commands[0].ShaderId, 7u);
    CHECK(Out.Commands[0].Clip.has_value());
    CHECK_EQ(Out.Commands[0].Clip->X, 2.0f);
    CHECK(!Out.Changed);
    // 顶点/索引逐字节一致。
    CHECK_EQ(Out.Vertices[0].U, Vertices[0].U);
    CHECK_EQ(Out.Indices[5], 3u);
}

TEST_CASE(MergeEmptyBatchSkipped)
{
    // 空批(IndexCount == 0)防御性跳过。
    RUIBatch Empty{};
    Empty.IndexCount = 0;
    std::vector<RUIBatch> Batches{ Empty };             // 命名对象: span 悬垂防御
    std::vector<UIVertex> NoVertices;
    std::vector<uint32_t> NoIndices;
    RUIFrame Frame;
    Frame.Batches     = Batches;
    Frame.RawVertices = NoVertices;
    Frame.RawIndices  = NoIndices;
    Frame.Changed     = true;

    UIDrawList Out;
    std::vector<RUIBatch> OutBatches;
    MergeToDrawList(Frame, OutBatches, Out);
    CHECK(Out.Commands.empty());
    CHECK(Out.Changed);
}

// ============================================================================
// fillBatchIds
// ============================================================================

TEST_CASE(FillBatchIdsNormalAndOverflowSafe)
{
    std::vector<RUIElement> Elements(6);
    std::vector<RUIBatch> Batches{
        RUIBatch{ .FirstElement = 0, .ElementCount = 3 },   // 回填 0..2
        RUIBatch{ .FirstElement = 4, .ElementCount = 2 },   // 回填 4..5
    };
    fillBatchIds(Elements, Batches);
    CHECK_EQ(Elements[0].BatchId, 0u);
    CHECK_EQ(Elements[2].BatchId, 0u);
    CHECK_EQ(Elements[4].BatchId, 1u);
    CHECK_EQ(Elements[5].BatchId, 1u);

    // 修复: 加法形式 FirstElement + ElementCount 会 32 位溢出回绕 —— 减法
    // 形式下畸形批次只回填有效区间, 无 UB/越界。
    std::vector<RUIElement> Bad(4);
    std::vector<RUIBatch> BadBatches{
        RUIBatch{ .FirstElement = 2, .ElementCount = 0xFFFFFFFFu },
    };
    fillBatchIds(Bad, BadBatches);
    CHECK_EQ(Bad[2].BatchId, 0u);
    CHECK_EQ(Bad[3].BatchId, 0u);
    CHECK_EQ(Bad[0].BatchId, 0u);   // 区间外保持默认
    CHECK_EQ(Bad[1].BatchId, 0u);
}
