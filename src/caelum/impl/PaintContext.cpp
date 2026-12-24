// PaintContext.cpp — 图元网格生成 + 三类栈烘焙 + 分段缓存.
//
// 实心图元约定: 纯色(TextureHandle{0})批次, UV 全零; 顶点在 append 时
// 烘焙当前变换(位置)与透明度(Tint.A)。裁剪在 pushClip 时烘焙为根空间
// AABB 并与父裁剪相交(评审 P2-5)。

#include <caelum/PaintContext.hpp>

#include <caelum/Error.hpp>
#include <caelum/TextLayout.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {

constexpr float Pi = 3.14159265358979323846f;
// 圆/圆角分段数(视觉平滑与顶点量的折中; 参考实现级别的分段密度).
constexpr uint32_t CircleSegments = 24;
constexpr uint32_t CornerSegments = 8;

void validateThickness(float Thickness)
{
    if (!std::isfinite(Thickness) || Thickness < 0)
    {
        throwInvalidArgument("Thickness must be finite and nonnegative");
    }
}

// 仿射变换求逆(2x2 线性部分 + 平移); 行列式退化时回退单位变换.
Transform AffineInverse(Transform const& T) noexcept
{
    float const Det = T.XX * T.YY - T.XY * T.YX;
    if (std::fabs(Det) < 1e-12f)
    {
        return {};
    }
    float const InvDet = 1.0f / Det;
    Transform R;
    R.XX =  T.YY * InvDet;
    R.XY = -T.XY * InvDet;
    R.YX = -T.YX * InvDet;
    R.YY =  T.XX * InvDet;
    R.TX = -(R.XX * T.TX + R.XY * T.TY);
    R.TY = -(R.YX * T.TX + R.YY * T.TY);
    return R;
}

void validateRadius(float Radius)
{
    if (!std::isfinite(Radius) || Radius < 0)
    {
        throwInvalidArgument("Radius must be finite and nonnegative");
    }
}

} // namespace

PaintContext::PaintContext(UIDrawList& DrawList, IUIRenderer* Renderer)
    : DrawList(DrawList), Renderer(Renderer)
{
}

std::optional<Rect> PaintContext::effectiveClip() const noexcept
{
    return Clips.back().Effective;
}

Transform const& PaintContext::currentTransform() const noexcept
{
    return Transforms.back();
}

Transform const& PaintContext::transform() const noexcept
{
    return currentTransform();
}

float PaintContext::currentOpacity() const noexcept
{
    return Opacities.back();
}

// ---- 分段缓存(评审 P2-9) ----

void PaintContext::beginSegment()
{
    Segment.clear();
    SegmentBase = currentTransform();
    SegmentWrapperKnown = false;
    SegmentOpen = true;
    ForceBatchBreak = true;   // 段边界: 下一批次不与上一段的末批次合并
}

void PaintContext::markSegmentWrapperPushed()
{
    if (SegmentOpen)
    {
        SegmentWrapperBase = currentTransform();
        SegmentWrapperKnown = true;
    }
}

void PaintContext::endSegment(PaintSegment& Out)
{
    SegmentOpen = false;
    Out.Valid = !Segment.Batches.empty();
    Out.Vertices.swap(Segment.Vertices);
    Out.Indices.swap(Segment.Indices);
    Out.Batches.swap(Segment.Batches);
    Segment.clear();
}

void PaintContext::appendCachedSegment(PaintSegment const& Segment)
{
    if (!Segment.Valid || Segment.Vertices.empty())
    {
        return;
    }
    // 重烘焙(评审 P2-9/P0-1): 顶点/裁剪记录在 wrapper 局部空间(含 onPaint
    // 内部的 pushTransform: 文字对齐偏移、复选框标签缩进等); 重放按当前
    // (含自身 wrapper 与祖先)变换烘焙恰好一次 —— 祖先与自身变换变化不影响
    // 缓存正确性(自身变换/内部偏移变化经失效位触发重记录).
    Transform const& B = currentTransform();
    const float Opacity = currentOpacity();
    const std::optional<Rect> ParentClip = effectiveClip();

    const uint32_t VertBase = static_cast<uint32_t>(DrawList.Vertices.size());
    for (UIVertex const& Src : Segment.Vertices)
    {
        UIVertex V = Src;
        V.Position = B.transformPoint(Src.Position);
        V.Tint = withAlpha(Src.Tint, Opacity);
        DrawList.Vertices.push_back(V);
    }
    for (PaintSegment::Batch const& Batch : Segment.Batches)
    {
        // 局部空间裁剪 → 根空间(一次烘焙); 按 IgnoreParentClip 与当前生效裁剪合成
        // (当前生效裁剪已含自身包装裁剪, 相交幂等).
        std::optional<Rect> RootClip =
            Batch.Clip ? std::optional<Rect>(transformedBounds(B, *Batch.Clip)) : std::nullopt;
        std::optional<Rect> Effective;
        if (Batch.IgnoreParentClip)
        {
            Effective = RootClip;
        }
        else if (ParentClip && RootClip)
        {
            Effective = intersect(*ParentClip, *RootClip);
        }
        else
        {
            Effective = ParentClip ? ParentClip : RootClip;
        }
        const uint32_t FirstIndex = static_cast<uint32_t>(DrawList.Indices.size());
        for (uint32_t I = 0; I < Batch.IndexCount; ++I)
        {
            DrawList.Indices.push_back(VertBase + Segment.Indices[Batch.FirstIndex + I]);
        }
        DrawList.Batches.push_back({FirstIndex, Batch.IndexCount, Batch.Texture, Effective});
    }
}

// ---- 批次追加 ----

void PaintContext::appendMesh(std::span<UIVertex const> Vertices,
                              std::span<uint32_t const> Indices, TextureHandle Texture)
{
    if (Vertices.empty() || Indices.empty())
    {
        return;
    }
    // 分段记录(评审 P2-9/P0-1): 顶点/裁剪存**局部空间**(Rel = 恒等).
    // 重发射时按当前(含自身 wrapper 的)变换烘焙恰好一次 —— 若记录期也烘
    // 自身 wrapper(旧实现), 干净帧重放会把 wrapper 应用两次: 顶点整体
    // 搬移、批次裁剪双移后与父裁剪相交成空矩形 → 整批被剔除(2026-12-22
    // 评审 P0-1 实测: frame2 即空裁剪 H=0).
    if (SegmentOpen)
    {
        ClipEntry const& Entry = Clips.back();
        // 顶点/裁剪统一记录到 wrapper 局部空间: 顶点乘 onPaint 内相对变换
        // (当前变换 ÷ wrapper 推入后的变换), 裁剪取当前生效根空间 AABB 再逆
        // 回 wrapper 局部空间。干净帧重放即保留文字对齐/标签缩进等内部变换,
        // 又不会把 wrapper 本身烘进缓存(否则控件移动/祖先变换会双算)。
        Transform const SegmentLocalBase = SegmentWrapperKnown ? SegmentWrapperBase : SegmentBase;
        Transform const RelTransform = AffineInverse(SegmentLocalBase).compose(currentTransform());
        std::optional<Rect> WrapperClip;
        if (Entry.Effective) {
            WrapperClip = transformedBounds(AffineInverse(SegmentLocalBase), *Entry.Effective);
        }
        if (!Segment.Batches.empty() && Segment.Batches.back().Texture == Texture &&
            Segment.Batches.back().Clip == WrapperClip &&
            Segment.Batches.back().IgnoreParentClip == Entry.IgnoreParent)
        {
            PaintSegment::Batch& B = Segment.Batches.back();
            B.IndexCount += static_cast<uint32_t>(Indices.size());
        }
        else
        {
            PaintSegment::Batch B;
            B.Texture = Texture;
            B.Clip = WrapperClip;
            B.IgnoreParentClip = Entry.IgnoreParent;
            B.FirstIndex = static_cast<uint32_t>(Segment.Indices.size());
            B.IndexCount = static_cast<uint32_t>(Indices.size());
            Segment.Batches.push_back(B);
        }
        const uint32_t LocalBase = static_cast<uint32_t>(Segment.Vertices.size());
        for (UIVertex const& Src : Vertices)
        {
            UIVertex V = Src;
            V.Position = RelTransform.transformPoint(Src.Position);   // 分段基点空间
            Segment.Vertices.push_back(V);
        }
        for (uint32_t Index : Indices)
        {
            Segment.Indices.push_back(LocalBase + Index);
        }
    }
    appendMeshBaked(Vertices, Indices, Texture, effectiveClip());
}

void PaintContext::appendMeshBaked(std::span<UIVertex const> Vertices,
                                   std::span<uint32_t const> Indices,
                                   TextureHandle Texture, std::optional<Rect> RootClip)
{
    Transform const& T = currentTransform();
    const float Opacity = currentOpacity();
    const uint32_t Base = static_cast<uint32_t>(DrawList.Vertices.size());
    for (UIVertex const& Src : Vertices)
    {
        UIVertex V = Src;
        V.Position = T.transformPoint(Src.Position);
        V.Tint = withAlpha(Src.Tint, Opacity);
        DrawList.Vertices.push_back(V);
    }
    const bool SameBatch = !ForceBatchBreak && !DrawList.Batches.empty() &&
                           DrawList.Batches.back().Texture == Texture &&
                           DrawList.Batches.back().Clip == RootClip;
    ForceBatchBreak = false;
    if (SameBatch)
    {
        UIDrawBatch& Batch = DrawList.Batches.back();
        Batch.IndexCount += static_cast<uint32_t>(Indices.size());
        for (uint32_t Index : Indices)
        {
            DrawList.Indices.push_back(Base + Index);   // 顶点全局追加, 索引用全局基准
        }
        return;
    }
    UIDrawBatch Batch;
    Batch.FirstIndex = static_cast<uint32_t>(DrawList.Indices.size());
    Batch.IndexCount = static_cast<uint32_t>(Indices.size());
    Batch.Texture = Texture;
    Batch.Clip = RootClip;
    for (uint32_t Index : Indices)
    {
        DrawList.Indices.push_back(Base + Index);
    }
    DrawList.Batches.push_back(Batch);
}

// ---- 裁剪/变换/透明度栈 ----

void PaintContext::pushClip(Rect Bounds, bool IgnoreParentClip)
{
    // 烘焙为根空间 AABB; 与父裁剪相交(评审 P2-5: 顶点与裁剪同处根空间).
    const std::optional<Rect> Own = transformedBounds(currentTransform(), Bounds);
    const std::optional<Rect> Parent = Clips.back().Effective;
    std::optional<Rect> Effective;
    if (IgnoreParentClip)
    {
        Effective = Own;   // 只被自身矩形裁剪(tooltip 越界绘制, §4.3)
    }
    else if (Parent && Own)
    {
        Effective = intersect(*Parent, *Own);
    }
    else
    {
        Effective = Parent ? Parent : Own;
    }
    Clips.push_back({std::optional<Rect>{Bounds}, IgnoreParentClip, Effective});
}

void PaintContext::popClip()
{
    CAELUM_ASSERT(Clips.size() > 1, "Clip stack underflow");
    Clips.pop_back();
}

void PaintContext::pushTransform(Transform const& Transform)
{
    Transforms.push_back(currentTransform().compose(Transform));
}

void PaintContext::popTransform()
{
    CAELUM_ASSERT(Transforms.size() > 1, "Transform stack underflow");
    Transforms.pop_back();
}

void PaintContext::pushOpacity(float Opacity)
{
    if (!std::isfinite(Opacity) || Opacity < 0 || Opacity > 1)
    {
        throwInvalidArgument("Opacity must be finite and within [0, 1]");
    }
    Opacities.push_back(currentOpacity() * Opacity);
}

void PaintContext::popOpacity()
{
    CAELUM_ASSERT(Opacities.size() > 1, "Opacity stack underflow");
    Opacities.pop_back();
}

// ---- 图元 ----

void PaintContext::drawLine(Point Start, Point End, Color Tint, float Thickness)
{
    validateThickness(Thickness);
    if (Start == End || Thickness <= 0)
    {
        return;
    }
    const Point Poly[2] = {Start, End};
    strokePath(Poly, Tint, Thickness, false);
}

void PaintContext::drawRect(Rect Bounds, Color Tint, float Thickness)
{
    strokeRect(Bounds, Tint, Thickness);
}

void PaintContext::strokeRect(Rect Bounds, Color Tint, float Thickness)
{
    validateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    const Point Poly[5] = {
        {Bounds.X, Bounds.Y}, {Bounds.X + Bounds.W, Bounds.Y}, {Bounds.X + Bounds.W, Bounds.Y + Bounds.H},
        {Bounds.X, Bounds.Y + Bounds.H}, {Bounds.X, Bounds.Y},
    };
    strokePath(Poly, Tint, Thickness, false);
}

void PaintContext::fillRect(Rect Bounds, Color Tint)
{
    const UIVertex Vertices[4] = {
        {{Bounds.X, Bounds.Y}, {0, 0}, Tint},
        {{Bounds.X + Bounds.W, Bounds.Y}, {0, 0}, Tint},
        {{Bounds.X + Bounds.W, Bounds.Y + Bounds.H}, {0, 0}, Tint},
        {{Bounds.X, Bounds.Y + Bounds.H}, {0, 0}, Tint},
    };
    const uint32_t Indices[6] = {0, 1, 2, 0, 2, 3};
    appendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::fillVerticalGradient(Rect Bounds, Color Top, Color Bottom)
{
    const UIVertex Vertices[4] = {
        {{Bounds.X, Bounds.Y}, {0, 0}, Top},
        {{Bounds.X + Bounds.W, Bounds.Y}, {0, 0}, Top},
        {{Bounds.X + Bounds.W, Bounds.Y + Bounds.H}, {0, 0}, Bottom},
        {{Bounds.X, Bounds.Y + Bounds.H}, {0, 0}, Bottom},
    };
    const uint32_t Indices[6] = {0, 1, 2, 0, 2, 3};
    appendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::fillRoundedRect(Rect Bounds, float Radius, Color Tint)
{
    validateRadius(Radius);
    if (Radius <= 0)
    {
        fillRect(Bounds, Tint);
        return;
    }
    // 圆角矩形外轮廓(scratch 复用, 评审 P2-10).
    ScratchOutline.clear();
    Radius = std::clamp(Radius, 0.0f, std::min(Bounds.W, Bounds.H) * 0.5f);
    if (Radius <= 1e-6f)
    {
        fillRect(Bounds, Tint);
        return;
    }
    const Point TL{Bounds.X + Radius, Bounds.Y + Radius};
    const Point TR{Bounds.X + Bounds.W - Radius, Bounds.Y + Radius};
    const Point BR{Bounds.X + Bounds.W - Radius, Bounds.Y + Bounds.H - Radius};
    const Point BL{Bounds.X + Radius, Bounds.Y + Bounds.H - Radius};
    auto Corner = [&](Point C, float StartAngle) {
        for (uint32_t I = 0; I <= CornerSegments; ++I)
        {
            const float A = StartAngle + (Pi * 0.5f) * static_cast<float>(I) / CornerSegments;
            ScratchOutline.push_back({C.x() + Radius * std::cos(A), C.y() + Radius * std::sin(A)});
        }
    };
    Corner(TR, -Pi * 0.5f);   // 右上: -90° → 0°
    Corner(BR, 0);             // 右下: 0° → 90°
    Corner(BL, Pi * 0.5f);    // 左下: 90° → 180°
    Corner(TL, Pi);           // 左上: 180° → 270°

    // 凸多边形三角扇(中心 = 外轮廓质心近似, 圆角凸轮廓对凸扇成立).
    ScratchVertices.clear();
    ScratchIndices.clear();
    Point Center{0, 0};
    for (Point P : ScratchOutline)
    {
        Center.x() += P.x();
        Center.y() += P.y();
    }
    Center.x() /= static_cast<float>(ScratchOutline.size());
    Center.y() /= static_cast<float>(ScratchOutline.size());
    ScratchVertices.push_back({Center, {0, 0}, Tint});
    for (Point P : ScratchOutline)
    {
        ScratchVertices.push_back({P, {0, 0}, Tint});
    }
    // 外轮廓为"三段直边 + 四段圆角弧", 末尾(TL 弧终点)与开头(TR 弧起点)
    // 之间的顶边未入轮廓 —— 必须补收口三角形 (0, N, 1)(评审修复: 原循环
    // I+1 <= size 在 I=size 处提前结束, 顶边楔形缺失 → 圆角矩形顶部空心).
    for (size_t I = 1; I <= ScratchOutline.size(); ++I)
    {
        ScratchIndices.push_back(0);
        ScratchIndices.push_back(static_cast<uint32_t>(I));
        ScratchIndices.push_back(static_cast<uint32_t>(I % ScratchOutline.size() + 1));
    }
    appendMesh(ScratchVertices, ScratchIndices, TextureHandle{});
}

void PaintContext::strokeRoundedRect(Rect Bounds, float Radius, Color Tint, float Thickness)
{
    validateRadius(Radius);
    validateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    ScratchOutline.clear();
    Radius = std::clamp(Radius, 0.0f, std::min(Bounds.W, Bounds.H) * 0.5f);
    if (Radius <= 1e-6f)
    {
        strokeRect(Bounds, Tint, Thickness);
        return;
    }
    const Point TL{Bounds.X + Radius, Bounds.Y + Radius};
    const Point TR{Bounds.X + Bounds.W - Radius, Bounds.Y + Radius};
    const Point BR{Bounds.X + Bounds.W - Radius, Bounds.Y + Bounds.H - Radius};
    const Point BL{Bounds.X + Radius, Bounds.Y + Bounds.H - Radius};
    auto Corner = [&](Point C, float StartAngle) {
        for (uint32_t I = 0; I <= CornerSegments; ++I)
        {
            const float A = StartAngle + (Pi * 0.5f) * static_cast<float>(I) / CornerSegments;
            ScratchOutline.push_back({C.x() + Radius * std::cos(A), C.y() + Radius * std::sin(A)});
        }
    };
    Corner(TR, -Pi * 0.5f);
    Corner(BR, 0);
    Corner(BL, Pi * 0.5f);
    Corner(TL, Pi);
    strokePath(ScratchOutline, Tint, Thickness, true);
}

void PaintContext::fillCircle(Point Center, float Radius, Color Tint)
{
    validateRadius(Radius);
    if (Radius <= 0)
    {
        return;
    }
    ScratchVertices.clear();
    ScratchIndices.clear();
    ScratchVertices.push_back({Center, {0, 0}, Tint});
    for (uint32_t I = 0; I <= CircleSegments; ++I)
    {
        const float A = 2.0f * Pi * static_cast<float>(I) / CircleSegments;
        ScratchVertices.push_back({{Center.x() + Radius * std::cos(A), Center.y() + Radius * std::sin(A)},
                                    {0, 0}, Tint});
    }
    for (uint32_t I = 1; I <= CircleSegments; ++I)
    {
        ScratchIndices.push_back(0);
        ScratchIndices.push_back(I);
        ScratchIndices.push_back(I + 1);
    }
    appendMesh(ScratchVertices, ScratchIndices, TextureHandle{});
}

void PaintContext::strokeCircle(Point Center, float Radius, Color Tint, float Thickness)
{
    validateRadius(Radius);
    validateThickness(Thickness);
    if (Radius <= 0 || Thickness <= 0)
    {
        return;
    }
    ScratchOutline.clear();
    for (uint32_t I = 0; I < CircleSegments; ++I)
    {
        const float A = 2.0f * Pi * static_cast<float>(I) / CircleSegments;
        ScratchOutline.push_back({Center.x() + Radius * std::cos(A), Center.y() + Radius * std::sin(A)});
    }
    strokePath(ScratchOutline, Tint, Thickness, true);
}

void PaintContext::drawArc(Point Center, float Radius, float StartAngle, float SweepAngle,
                           Color Tint, float Thickness)
{
    validateRadius(Radius);
    validateThickness(Thickness);
    if (Radius <= 0 || Thickness <= 0 || std::abs(SweepAngle) < 1e-4f)
    {
        return;
    }
    // 按弧长自适应分段(每段 ≤ 4°, 上下限保护顶点量).
    uint32_t Segments = static_cast<uint32_t>(std::abs(SweepAngle) / (Pi / 45.0f)) + 1;
    Segments = std::clamp(Segments, 2u, 96u);
    ScratchOutline.clear();
    for (uint32_t I = 0; I <= Segments; ++I)
    {
        const float A = StartAngle + SweepAngle * static_cast<float>(I) / Segments;
        ScratchOutline.push_back({Center.x() + Radius * std::cos(A),
                                  Center.y() + Radius * std::sin(A)});
    }
    strokePath(ScratchOutline, Tint, Thickness, false);
}

void PaintContext::drawPoint(Point Position, Color Tint, float Thickness)
{
    validateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    fillCircle(Position, Thickness * 0.5f, Tint);
}

void PaintContext::fillPath(std::span<Point const> Points, Color Tint)
{
    if (Points.size() < 3)
    {
        return;
    }
    ScratchVertices.clear();
    ScratchIndices.clear();
    ScratchVertices.reserve(Points.size());
    ScratchIndices.reserve((Points.size() - 2) * 3);
    for (Point P : Points)
    {
        ScratchVertices.push_back({P, {0, 0}, Tint});
    }
    for (size_t I = 1; I + 1 < Points.size(); ++I)
    {
        ScratchIndices.push_back(0);
        ScratchIndices.push_back(static_cast<uint32_t>(I));
        ScratchIndices.push_back(static_cast<uint32_t>(I + 1));
    }
    appendMesh(ScratchVertices, ScratchIndices, TextureHandle{});
}

void PaintContext::strokePath(std::span<Point const> Points, Color Tint, float Thickness, bool Closed)
{
    validateThickness(Thickness);
    if (Points.size() < 2 || Thickness <= 0)
    {
        return;
    }
    const float Half = Thickness * 0.5f;
    ScratchVertices.clear();
    ScratchIndices.clear();
    const size_t SegmentCount = Closed && Points.size() > 2 ? Points.size() : Points.size() - 1;
    ScratchVertices.reserve(SegmentCount * 4);
    ScratchIndices.reserve(SegmentCount * 6);

    auto EmitSegment = [&](Point A, Point B) {
        float Dx = B.x() - A.x(), Dy = B.y() - A.y();
        const float Len = std::sqrt(Dx * Dx + Dy * Dy);
        if (Len <= 1e-6f)
        {
            return;
        }
        const float Nx = -Dy / Len, Ny = Dx / Len;
        const Point P0{A.x() + Nx * Half, A.y() + Ny * Half};
        const Point P1{A.x() - Nx * Half, A.y() - Ny * Half};
        const Point P2{B.x() - Nx * Half, B.y() - Ny * Half};
        const Point P3{B.x() + Nx * Half, B.y() + Ny * Half};
        const uint32_t Base = static_cast<uint32_t>(ScratchVertices.size());
        const Point UV{0, 0};
        ScratchVertices.push_back({P0, UV, Tint});
        ScratchVertices.push_back({P1, UV, Tint});
        ScratchVertices.push_back({P2, UV, Tint});
        ScratchVertices.push_back({P3, UV, Tint});
        ScratchIndices.insert(ScratchIndices.end(), {Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
    };

    for (size_t I = 0; I + 1 < Points.size(); ++I)
    {
        EmitSegment(Points[I], Points[I + 1]);
    }
    if (Closed && Points.size() > 2)
    {
        EmitSegment(Points.back(), Points.front());
    }
    if (!ScratchVertices.empty())
    {
        appendMesh(ScratchVertices, ScratchIndices, TextureHandle{});
    }
}

void PaintContext::drawImage(TextureHandle Texture, Rect Destination, Rect SourceUV, Color Tint)
{
    if (Destination.W <= 0 || Destination.H <= 0)
    {
        return;
    }
    const Point Quad[4] = {
        {Destination.X, Destination.Y},
        {Destination.X + Destination.W, Destination.Y},
        {Destination.X + Destination.W, Destination.Y + Destination.H},
        {Destination.X, Destination.Y + Destination.H},
    };
    const UIVertex Vertices[4] = {
        {Quad[0], {SourceUV.X, SourceUV.Y}, Tint},
        {Quad[1], {SourceUV.X + SourceUV.W, SourceUV.Y}, Tint},
        {Quad[2], {SourceUV.X + SourceUV.W, SourceUV.Y + SourceUV.H}, Tint},
        {Quad[3], {SourceUV.X, SourceUV.Y + SourceUV.H}, Tint},
    };
    const uint32_t Indices[6] = {0, 1, 2, 0, 2, 3};
    appendMesh(Vertices, Indices, Texture);
}

void PaintContext::drawTextLayout(TextLayout const& Layout, Point Origin, Color Tint)
{
    for (TextGlyph const& Glyph : Layout.Glyphs)
    {
        Rect Bounds = Glyph.Bounds;
        Bounds.X += Origin.x();
        Bounds.Y += Origin.y();
        // 彩色字形(BGRA 直通)只调透明度, 灰度字形按 Tint 调制(参考实现原样).
        drawImage(Glyph.Texture, Bounds, Glyph.UV, Glyph.Colored ? Color{1, 1, 1, Tint.a()} : Tint);
    }
}

} // namespace caelum::ui
