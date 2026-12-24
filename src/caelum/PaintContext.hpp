// PaintContext.hpp — 绘制上下文(§4.2 原语全集): onPaint 的产物收集器.
//
// 与参考实现一致: 图元使用逻辑坐标; 变换/裁剪/透明度三类栈, push/pop 必须
// 配对(栈平衡由 CAELUM_ASSERT 在 Debug 执法)。
//
// 本实现的两处升级(评审修复):
//   * 裁剪契约(P2-5): 批次裁剪记录**根空间 AABB** —— pushClip 时把局部矩形
//     经当前变换烘焙, 并与父裁剪相交(IgnoreParentClip = 只取自身矩形, 不忽略
//     全部裁剪); 顶点与裁剪同处根空间, 渲染器可直接应用;
//   * 分段缓存(P2-9): beginSegment/endSegment 把单个控件的绘制记录为
//     **局部空间**分段(PaintSegment), 干净控件经 appendCachedSegment 以当前
//     变换/透明度重发射 —— 脏子树重绘, 干净子树跳过 onPaint 与网格重建,
//     且祖先变换变化不影响缓存正确性(重发射时烘焙).
//
// 当前原语子集: drawLine/drawRect/strokeRect/fillRect/fillRoundedRect/
// strokeRoundedRect/fillCircle/strokeCircle/drawPoint/fillPath/strokePath/
// drawImage/drawTextLayout + push/pop Clip(含 IgnoreParentClip)/Transform/
// Opacity. 虚线/九宫格随后续里程碑补.

#pragma once

#include <caelum/DrawList.hpp>
#include <caelum/IRenderer.hpp>

#include <optional>
#include <span>
#include <vector>

namespace caelum::ui {

struct TextLayout;   // 见 <caelum/TextLayout.hpp>

// 控件绘制分段缓存(评审 P2-9 局部重绘的载体).
// 顶点/索引为**控件局部空间**(即 onPaint 传入的原样坐标, Rel = 恒等)与
// 未调制的 Tint; 批次裁剪为**局部空间 AABB** + IgnoreParentClip 标志 ——
// 重发射时按当前(含自身 wrapper 与祖先)变换/透明度烘焙恰好一次
// (评审 P0-1: 记录期烘焙自身 wrapper 会在干净帧重放时双重变换).
struct PaintSegment
{
    struct Batch
    {
        TextureHandle Texture;
        std::optional<Rect> Clip;      // 局部空间 AABB; nullopt = 本段无显式裁剪
        bool IgnoreParentClip{false};
        uint32_t FirstIndex{0};
        uint32_t IndexCount{0};
    };

    bool Valid{false};
    std::vector<UIVertex> Vertices;    // 局部空间
    std::vector<uint32_t> Indices;
    std::vector<Batch> Batches;

    void clear() noexcept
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

    [[nodiscard]] IUIRenderer* renderer() const noexcept { return Renderer; }

    // ---- 图元(逻辑坐标; 粗细必须为有限非负) ----
    void drawLine(Point Start, Point End, Color Tint, float Thickness = 1);
    void drawRect(Rect Bounds, Color Tint, float Thickness = 1);
    void strokeRect(Rect Bounds, Color Tint, float Thickness = 1);
    void fillRect(Rect Bounds, Color Tint);
    // 垂直渐变矩形(顶部颜色 → 底部颜色线性插值; 顶点色通道, 无需纹理).
    void fillVerticalGradient(Rect Bounds, Color Top, Color Bottom);
    void fillRoundedRect(Rect Bounds, float Radius, Color Tint);
    void strokeRoundedRect(Rect Bounds, float Radius, Color Tint, float Thickness = 1);
    void fillCircle(Point Center, float Radius, Color Tint);
    void strokeCircle(Point Center, float Radius, Color Tint, float Thickness = 1);
    // 圆弧(环形开口扇): StartAngle/SweepAngle 为弧度, 逆时针为正; Thickness 为线宽.
    void drawArc(Point Center, float Radius, float StartAngle, float SweepAngle,
                 Color Tint, float Thickness = 1);
    // 实心圆点(Thickness 为直径).
    void drawPoint(Point Position, Color Tint, float Thickness = 1);
    // 任意路径填充(凸多边形三角扇, 需至少 3 点)与描边(线段折线).
    void fillPath(std::span<Point const> Points, Color Tint);
    void strokePath(std::span<Point const> Points, Color Tint, float Thickness = 1, bool Closed = false);
    // 图片(图集 UV 子区域 + 调制色).
    void drawImage(TextureHandle Texture, Rect Destination, Rect SourceUV = {0, 0, 1, 1},
                   Color Tint = {1, 1, 1, 1});
    // 文本排版(§11): 字形四边形按 Origin 平移; 彩色字形直通(仅透明度调制),
    // 灰度字形按 Tint 调制.
    void drawTextLayout(TextLayout const& Layout, Point Origin, Color Tint);

    // ---- 三类栈(异常安全: 失败路径同样弹出) ----
    // IgnoreParentClip: 只被自身矩形裁剪, 忽略父裁剪(tooltip 越界绘制, §4.3);
    // 裁剪在 pushClip 时烘焙为根空间 AABB 并与父裁剪相交(评审 P2-5).
    void pushClip(Rect Bounds, bool IgnoreParentClip = false);
    void popClip();
    void pushTransform(Transform const& Transform);
    void popTransform();
    void pushOpacity(float Opacity);
    void popOpacity();

    // ---- 分段缓存(评审 P2-9) ----
    // 开始记录本控件的绘制分段(须在控件推入自身变换/裁剪前调用); 下一批次
    // 强制开新批(段边界不跨批合并).
    void beginSegment();
    // 结束并移交分段(空绘制 → Out.Valid = false).
    void endSegment(PaintSegment& Out);
    // 以当前(含自身 wrapper 与祖先)变换/透明度/裁剪重发射缓存分段 ——
    // 调用方须已推入自身包装变换与裁剪(与记录时同栈形).
    // 分段顶点/裁剪记录在"wrapper 局部空间"(见 markSegmentWrapperPushed),
    // 已包含 onPaint 内部的 pushTransform(文字对齐偏移/复选框标签缩进) ——
    // 干净帧重放时内部变换不丢失、wrapper 也不重复烘焙。
    void appendCachedSegment(PaintSegment const& Segment);
    // 记录"本控件 wrapper 刚推入"(须在 beginSegment 之后、pushTransform
    // (Wrapper) 之后立即调用): 此后 onPaint 内的变换作为相对偏移进入缓存.
    void markSegmentWrapperPushed();

    // 当前生效裁剪(根空间; 测试/调试用).
    [[nodiscard]] std::optional<Rect> effectiveClip() const noexcept;
    // 当前生效变换(最近一次 pushTransform 后的累计变换; 分段缓存重放用).
    [[nodiscard]] Transform const& transform() const noexcept;

private:
    struct ClipEntry
    {
        std::optional<Rect> Local;      // 局部空间矩形(分段缓存记录用)
        bool IgnoreParent{false};
        std::optional<Rect> Effective;  // 根空间(已与父相交)
    };

    void appendMesh(std::span<UIVertex const> Vertices, std::span<uint32_t const> Indices,
                    TextureHandle Texture);
    void appendMeshBaked(std::span<UIVertex const> Vertices, std::span<uint32_t const> Indices,
                         TextureHandle Texture, std::optional<Rect> RootClip);
    [[nodiscard]] Transform const& currentTransform() const noexcept;
    [[nodiscard]] float currentOpacity() const noexcept;

    UIDrawList& DrawList;
    IUIRenderer* Renderer;
    std::vector<ClipEntry> Clips{{std::nullopt, false, std::nullopt}};  // 栈底 = 无裁剪
    std::vector<Transform> Transforms{Transform{}};                     // 栈底 = 单位变换
    std::vector<float> Opacities{1.0f};                                 // 栈底 = 1

    // ---- 分段记录状态 ----
    PaintSegment Segment;       // 当前分段积累(复用缓冲)
    bool SegmentOpen{false};
    bool ForceBatchBreak{false};
    Transform SegmentBase{};    // beginSegment 时的累计变换(兜底基点)
    Transform SegmentWrapperBase{};   // wrapper 推入后的累计变换(缓存记录空间)
    bool SegmentWrapperKnown{false};

    // ---- 图元 scratch(评审 P2-10: 逐图元零分配) ----
    std::vector<Point> ScratchOutline;
    std::vector<UIVertex> ScratchVertices;
    std::vector<uint32_t> ScratchIndices;
};

} // namespace caelum::ui
