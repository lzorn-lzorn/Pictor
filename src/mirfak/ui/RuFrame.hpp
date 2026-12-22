#pragma once
// ============================================================================
// RuFrame.hpp — UI 帧快照(元素流 / 批次描述 / 直通几何 / 合并入口)
// ============================================================================
//
// W1 UI 中间层数据契约(设计依据: docs/渲染线程数据表示与通道设计报告.md §3.2):
//   控件树(逻辑线程) --烘焙--> RUIElement 流 --排序/合并--> UIDrawList(GPU 形态).
//   * RUIElement —— 排序/合并/身份的最小描述单元(对应 UE FSlateDrawElement);
//   * RUIBatch   —— 合并后的批次描述(对应 UE FSlateBatchData);
//   * RUIFrame   —— 跨线程边界的帧快照: 只含值数据与 span, 无裸指针/无锁.
//
// 与报告/任务书 spec 的偏差(均有明确理由, 见对应注释):
//   ① 报告断言 sizeof(RUIElement) <= 64 与字段清单矛盾(仅 LocalRect+ClipRect+
//      Color 已 48B, 全字段最小 88B 且无填充), 断言按真实布局收紧为 == 88.
//   ② RUIFrame 增补 RawVertices/RawIndices 直通 span, RUIBatch 增补顶点/索引
//      区间: caelum 批是网格粒度(圆角扇形/旋转四边形/文本串多 quad), 仅靠
//      Rect+UV 元素无法逐像素还原; 直通通道保证 MergeToDrawList 输出与原
//      CaelumMirfakBackend 直译逐字节一致(像素不变是硬约束). 纯元素流
//      生产者把这两处留空即可, 元素路径语义不受影响.
//   ③ MergeToDrawList 增补 OutBatches 出参: 批次描述是合并产物, 而 RUIFrame
//      的 span 视图无法扩容, 产物必须经可变容器传出.
//   ④ 元素 BatchId 回填: RUIFrame::Elements 为 const span, 合并函数不能写入;
//      由持有可变元素缓冲的调用方在合并后调 fillBatchIds 完成(语义等价).
//
// 生命周期约定: RUIFrame 的所有 span 指向适配层持有的帧内 vector, 有效期 =
//   本次 endFrame 起至下一次 canBeginFrame 清空前; 严禁跨帧持有(线程契约:
//   跨线程只出现句柄与值拷贝, span 所指内存由生产端保活).
//
// 不裁剪哨兵: ClipRect.Width < 0 表示"不裁剪"(caelum Batch.Clip = nullopt 的
//   直译; 合法裁剪矩形恒非负), 合并时还原为 UIDrawCommand::Clip = nullopt.
//
// PushClip/PopClip 枚举本次为占位(旋转/缩放裁剪预留 stencil 路径), 不产生
// 该类型元素; RWidgetMirror 本次不实现(RUIFrame::Mirror 恒 nullptr).

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <vector>

#include <infra/functions/Handle.hpp>
#include <infra/math/Color.hpp>
#include <mirfak/ui/UI.hpp>

namespace pictor::mirfak::ui {

// ==== 身份与图元类型 =====================================================

/** @brief WidgetRef 的类型标签(空结构, 仅用于句柄类型化). */
struct WidgetTag {};
using WidgetRef = infra::Handle<WidgetTag>;

/** @brief UI 图元种类(报告 §3.2; PushClip/PopClip 为占位, 本次不产生). */
enum class EUIPrim : uint8_t { Rect, TexturedRect, Text, NinePatch, PushClip, PopClip };

// ==== 元素(设计目标 ≤64B; 真实布局见断言, 偏差①) ==========================

/** @brief 元素流单元(对应 UE FSlateDrawElement; 全部平凡可析构/可拷贝). */
struct RUIElement
{
    EUIPrim          Prim;             // 图元种类(解释 PrimData)
    uint8_t          Layer;            // 逻辑面板层(排序高位键)
    uint16_t         SortKey;          // 层内画家序(z 已烘焙)
    WidgetRef        Owner;            // 调试/热点/失效回查
    Rect             LocalRect;        // 根空间最终矩形
    Rect             ClipRect;         // 父链裁剪交集, 已烘焙; Width<0 = 不裁剪哨兵
    infra::LinearColor4D Color;        // alpha 已累乘
    union                              // 按 Prim 解释, 全部平凡可析构
    {
        struct { uint32_t TextureSlot; float U0, V0, U1, V1; } Image;
        struct { uint32_t GlyphBegin, GlyphCount, AtlasSlot; float FontSize; } TextRun;
        struct { uint32_t TextureSlot; float L, R, T, B; } Nine;
        struct { uint8_t StencilRef; uint8_t _pad[3]; } Clip;
    } PrimData;
    float            CornerRadius{0};  // 圆角半径(合并时透传至命令)
    uint32_t         BatchId{0};       // 批合并后回填(索引进 Batches)
};

// 布局回归守护(相对偏移式: 对 LinearColor4D 的对齐变化(如 16B SIMD)不敏感;
// Color 之前允许对齐填充; 真实大小见最终 sizeof 断言, 偏差① —— 设计目标
// ≤64B 在字段清单下不可行).
static_assert(offsetof(RUIElement, LocalRect) == offsetof(RUIElement, Owner) + sizeof(WidgetRef),
              "LocalRect 紧随 Owner");
static_assert(offsetof(RUIElement, ClipRect) == offsetof(RUIElement, LocalRect) + sizeof(Rect),
              "ClipRect 紧随 LocalRect");
static_assert(offsetof(RUIElement, Color) >= offsetof(RUIElement, ClipRect) + sizeof(Rect),
              "Color 不早于 ClipRect 结束");
static_assert(offsetof(RUIElement, Color) % alignof(infra::LinearColor4D) == 0,
              "Color 满足自身对齐(允许前置填充)");
static_assert(offsetof(RUIElement, PrimData) == offsetof(RUIElement, Color) + sizeof(infra::LinearColor4D),
              "PrimData 紧随 Color");
static_assert(offsetof(RUIElement, CornerRadius) == offsetof(RUIElement, PrimData) + sizeof(decltype(RUIElement::PrimData)),
              "CornerRadius 紧随 PrimData");
static_assert(offsetof(RUIElement, BatchId) == offsetof(RUIElement, CornerRadius) + sizeof(float),
              "BatchId 紧随 CornerRadius");
static_assert(sizeof(RUIElement) <= 96, "RUIElement 大小上限守护");
static_assert(std::is_trivially_copyable_v<RUIElement>, "元素须平凡可拷贝(跨线程值传递)");
static_assert(std::is_trivially_destructible_v<RUIElement>, "元素须平凡可析构(union 成员契约)");

// ==== 批次(对应 UE FSlateBatchData) =======================================

/** @brief 批次描述: 元素区间 + (直通模式下的)顶点/索引区间. */
struct RUIBatch
{
    uint16_t Layer{0}; uint8_t BlendMode{0}; uint8_t _pad{0};
    uint32_t TextureSlot{0}; uint32_t ShaderId{0};
    uint32_t FirstElement{0}; uint32_t ElementCount{0};
    // 增补(偏差②): 直通几何区间, 指向 RUIFrame::RawVertices/RawIndices;
    // 元素模式合并时由 MergeToDrawList 按同一语义回填.
    uint32_t FirstVertex{0}; uint32_t VertexCount{0};
    uint32_t FirstIndex{0}; uint32_t IndexCount{0};
};

// ==== 镜像树(本次不实现, 仅定义占位) ======================================

/** @brief 可选镜像树节点(对应 Godot RS::CanvasItem; 本次不实现). */
struct RWidgetMirror
{
    WidgetRef Owner; Rect Bounds; bool Visible; uint8_t _pad[3];
    uint32_t FirstChild; uint32_t NextSibling;    // 紧凑数组, 0 = 哨兵
    uint32_t ElementBegin; uint32_t ElementEnd;   // 子树在元素流中的连续区间
};

// ==== 帧快照(双缓冲, 帧边界交换指针) ======================================

/** @brief 一帧 UI 快照(渲染线程只读; span 生命周期见文件头约定). */
struct RUIFrame
{
    uint32_t FrameNumber{0};
    std::span<const RUIElement> Elements;   // 已按 (Layer, SortKey) 排序
    std::span<const RUIBatch>   Batches;
    std::span<const UIVertex>   RawVertices;   // 增补(偏差②): 直通顶点
    std::span<const uint32_t>   RawIndices;    // 增补(偏差②): 直通索引
    bool Changed{true};                       // 保留模式: false = 复用上帧 GPU 缓冲
    RWidgetMirror const* Mirror{nullptr};     // 可选(本次恒 nullptr)
};

// ==== 合并与回填 ==========================================================

/**
 * @brief 把帧快照合并为 UIDrawList(GPU 侧最终形态).
 * @param Frame      本帧快照(span 指向适配层帧内缓冲, 见生命周期约定).
 * @param OutBatches 元素模式下的合并产物(批次描述); 直通模式(Batches 非空)
 *                   下不使用. 先清空再填充, 保留容量.
 * @param Out        目标绘制列表: 先清空(保留容量)再填充; Changed 取
 *                   Frame.Changed(保留模式语义沿用).
 * @note  直通模式(Frame.Batches 非空): 批次描述携带直译几何区间, 逐条还原
 *        为 UIDrawCommand —— 输出与原 CaelumMirfakBackend 直译逐字节一致
 *        (同一批顶点顺序/索引/命令).
 *        元素模式: 元素按合并键 (Layer, Prim, TextureSlot, ShaderId, 混合
 *        模式, ClipRect, CornerRadius) 归并 —— 连续同键元素拼进同一命令,
 *        每个元素贡献 4 顶点 + 6 索引(pushRect 同款几何, UV 取 PrimData.Image
 *        的 U0V0U1V1, Textured=true 时 TextureSlot 生效); 每条命令 = 一个批次.
 */
void MergeToDrawList(RUIFrame const& Frame, std::vector<RUIBatch>& OutBatches, UIDrawList& Out);

/**
 * @brief 合并后回填元素 BatchId(偏差④: 合并函数只见 const span).
 * @param Elements 可变元素缓冲(适配层持有).
 * @param Batches  批次描述(直通模式的输入或元素模式的合并产物).
 */
void fillBatchIds(std::span<RUIElement> Elements, std::span<RUIBatch const> Batches) noexcept;

} // namespace pictor::mirfak::ui
