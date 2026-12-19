// PaintContext.hpp — 绘制上下文(§4.2 原语全集): onPaint 的产物收集器.
//
// 与参考实现一致: 图元使用逻辑坐标; 变换/裁剪/透明度三类栈, push/pop 必须
// 配对(栈平衡由 CAELUM_ASSERT 在 Debug 执法)。
//
// 本实现的两处升级(评审修复):
//   * 裁剪契约(P2-5): 批次裁剪记录**根空间 AABB** —— PushClip 时把局部矩形
//     经当前变换烘焙, 并与父裁剪相交(IgnoreParentClip = 只取自身矩形, 不忽略
//     全部裁剪); 顶点与裁剪同处根空间, 渲染器可直接应用;
//   * 分段缓存(P2-9): BeginSegment/EndSegment 把单个控件的绘制记录为
//     **局部空间**分段(PaintSegment), 干净控件经 AppendCachedSegment 以当前
//     变换/透明度重发射 —— 脏子树重绘, 干净子树跳过 OnPaint 与网格重建,
//     且祖先变换变化不影响缓存正确性(重发射时烘焙).
//
// 当前原语子集: drawLine/drawRect/strokeRect/fillRect/fillRoundedRect/
// strokeRoundedRect/fillCircle/strokeCircle/drawPoint/fillPath/strokePath/
// drawImage + push/pop Clip(含 IgnoreParentClip)/Transform/Opacity.
// 虚线/九宫格/文本运行随后续里程碑补.

#pragma once

#include <caelum/DrawList.hpp>
#include <caelum/IRenderer.hpp>

#include <optional>
#include <span>
#include <vector>

namespace caelum::ui {

// 控件绘制分段缓存(评审 P2-9 局部重绘的载体).
// 顶点/索引为**控件包装空间**(相对控件自身 wrapper 变换, 由 BeginSegment 时
// 的祖先链基准换算)与未调制的 Tint; 批次裁剪为**包装空间 AABB** +
// IgnoreParentClip 标志 —— 重发射时按当前(含祖先)变换/透明度重新烘焙,
// 因此祖先的变换/透明度变化无需使缓存失效.
struct PaintSegment
{
    struct Batch
    {
        TextureHandle Texture;
        std::optional<Rect> Clip;      // 包装空间 AABB; nullopt = 本段无显式裁剪
        bool IgnoreParentClip{false};
        std::uint32_t FirstIndex{0};
        std::uint32_t IndexCount{0};
    };

    bool Valid{false};
    std::vector<UIVertex> Vertices;    // 包装空间
    std::vector<std::uint32_t> Indices;
    std::vector<Batch> Batches;

    void Clear() noexcept
    {
        Valid = false;
        Vertices.clear();
        Indices.clear();
        Batches.clear();
    }
};

class PaintContext
{
public:
    // DrawList: 本帧累积目标(调用方帧间复用); Renderer: 可选, 供控件绘制期上传纹理.
    explicit PaintContext(UIDrawList& DrawList, IUIRenderer* Renderer = nullptr);

    [[nodiscard]] IUIRenderer* GetRenderer() const noexcept { return Renderer; }

    // ---- 图元(逻辑坐标; 粗细必须为有限非负) ----
    void DrawLine(Point Start, Point End, Color Tint, float Thickness = 1);
    void DrawRect(Rect Rect_, Color Tint, float Thickness = 1);
    void StrokeRect(Rect Rect_, Color Tint, float Thickness = 1);
    void FillRect(Rect Rect_, Color Tint);
    void FillRoundedRect(Rect Rect_, float Radius, Color Tint);
    void StrokeRoundedRect(Rect Rect_, float Radius, Color Tint, float Thickness = 1);
    void FillCircle(Point Center, float Radius, Color Tint);
    void StrokeCircle(Point Center, float Radius, Color Tint, float Thickness = 1);
    // 实心圆点(Thickness 为直径).
    void DrawPoint(Point Position, Color Tint, float Thickness = 1);
    // 任意路径填充(凸多边形三角扇, 需至少 3 点)与描边(线段折线).
    void FillPath(std::span<Point const> Points, Color Tint);
    void StrokePath(std::span<Point const> Points, Color Tint, float Thickness = 1, bool Closed = false);
    // 图片(图集 UV 子区域 + 调制色).
    void DrawImage(TextureHandle Texture, Rect Destination, Rect SourceUV = {0, 0, 1, 1},
                   Color Tint = {1, 1, 1, 1});

    // ---- 三类栈(异常安全: 失败路径同样弹出) ----
    // IgnoreParentClip: 只被自身矩形裁剪, 忽略父裁剪(tooltip 越界绘制, §4.3);
    // 裁剪在 PushClip 时烘焙为根空间 AABB 并与父裁剪相交(评审 P2-5).
    void PushClip(Rect Rect_, bool IgnoreParentClip = false);
    void PopClip();
    void PushTransform(Transform const& Transform_);
    void PopTransform();
    void PushOpacity(float Opacity);
    void PopOpacity();

    // ---- 分段缓存(评审 P2-9) ----
    // 开始记录本控件的绘制分段(捕获当前祖先链为包装基准); 须在控件推入自身
    // 变换/裁剪前调用; 下一批次强制开新批(段边界不跨批合并).
    void BeginSegment();
    // 结束并移交分段(空绘制 → Out.Valid = false).
    void EndSegment(PaintSegment& Out);
    // 以当前(含祖先)变换/透明度/裁剪重发射缓存分段 —— 调用方须已推入自身
    // 包装变换与裁剪(与记录时同栈形).
    void AppendCachedSegment(PaintSegment const& Segment);

    // 当前生效裁剪(根空间; 测试/调试用).
    [[nodiscard]] std::optional<Rect> GetEffectiveClip() const noexcept;

private:
    struct ClipEntry
    {
        std::optional<Rect> Local;      // 局部空间矩形(分段缓存记录用)
        bool IgnoreParent{false};
        std::optional<Rect> Effective;  // 根空间(已与父相交)
    };

    void AppendMesh(std::span<UIVertex const> Vertices, std::span<std::uint32_t const> Indices,
                    TextureHandle Texture);
    void AppendMeshBaked(std::span<UIVertex const> Vertices, std::span<std::uint32_t const> Indices,
                         TextureHandle Texture, std::optional<Rect> RootClip);
    [[nodiscard]] std::optional<Rect> EffectiveClip() const noexcept;
    [[nodiscard]] Transform const& CurrentTransform() const noexcept;
    [[nodiscard]] float CurrentOpacity() const noexcept;

    UIDrawList& DrawList;
    IUIRenderer* Renderer;
    std::vector<ClipEntry> Clips{{std::nullopt, false, std::nullopt}};  // 栈底 = 无裁剪
    std::vector<Transform> Transforms{Transform{}};                     // 栈底 = 单位变换
    std::vector<float> Opacities{1.0f};                                 // 栈底 = 1

    // ---- 分段记录状态 ----
    PaintSegment Segment_;       // 当前分段积累(复用缓冲)
    Transform WrapperBase_{};    // BeginSegment 时的祖先链(包装基准)
    bool SegmentOpen_{false};
    bool ForceBatchBreak_{false};

    // ---- 图元 scratch(评审 P2-10: 逐图元零分配) ----
    std::vector<Point> ScratchOutline_;
    std::vector<UIVertex> ScratchVertices_;
    std::vector<std::uint32_t> ScratchIndices_;
};

} // namespace caelum::ui
