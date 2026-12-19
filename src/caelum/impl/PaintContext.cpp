// PaintContext.cpp — 图元网格生成 + 三类栈烘焙 + 分段缓存.
//
// 实心图元约定: 纯色(TextureHandle{0})批次, UV 全零; 顶点在 append 时
// 烘焙当前变换(位置)与透明度(Tint.A)。裁剪在 PushClip 时烘焙为根空间
// AABB 并与父裁剪相交(评审 P2-5)。

#include <caelum/PaintContext.hpp>

#include <caelum/Error.hpp>
#include <caelum/WidgetGeometry.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {

constexpr float kPi = 3.14159265358979323846f;
// 圆/圆角分段数(视觉平滑与顶点量的折中; 参考实现级别的分段密度).
constexpr std::uint32_t kCircleSegments = 24;
constexpr std::uint32_t kCornerSegments = 8;

void ValidateThickness(float Thickness)
{
    if (!std::isfinite(Thickness) || Thickness < 0)
    {
        ThrowInvalidArgument("Thickness must be finite and nonnegative");
    }
}

void ValidateRadius(float Radius)
{
    if (!std::isfinite(Radius) || Radius < 0)
    {
        ThrowInvalidArgument("Radius must be finite and nonnegative");
    }
}

} // namespace

PaintContext::PaintContext(UIDrawList& DrawList, IUIRenderer* Renderer)
    : DrawList(DrawList), Renderer(Renderer)
{
}

std::optional<Rect> PaintContext::EffectiveClip() const noexcept
{
    return Clips.back().Effective;
}

std::optional<Rect> PaintContext::GetEffectiveClip() const noexcept
{
    return EffectiveClip();
}

Transform const& PaintContext::CurrentTransform() const noexcept
{
    return Transforms.back();
}

float PaintContext::CurrentOpacity() const noexcept
{
    return Opacities.back();
}

// ---- 分段缓存(评审 P2-9) ----

void PaintContext::BeginSegment()
{
    Segment_.Clear();
    WrapperBase_ = CurrentTransform();   // 祖先链基准(包装空间换算)
    SegmentOpen_ = true;
    ForceBatchBreak_ = true;   // 段边界: 下一批次不与上一段的末批次合并
}

void PaintContext::EndSegment(PaintSegment& Out)
{
    SegmentOpen_ = false;
    Out.Valid = !Segment_.Batches.empty();
    Out.Vertices.swap(Segment_.Vertices);
    Out.Indices.swap(Segment_.Indices);
    Out.Batches.swap(Segment_.Batches);
    Segment_.Clear();
}

void PaintContext::AppendCachedSegment(PaintSegment const& Segment)
{
    if (!Segment.Valid || Segment.Vertices.empty())
    {
        return;
    }
    // 重烘焙(评审 P2-9): 顶点/裁剪为包装空间, 按当前(含祖先)变换/透明度/
    // 裁剪重新发射 —— 祖先变换/透明度变化不影响缓存正确性.
    Transform const B = CurrentTransform();
    const float Opacity = CurrentOpacity();
    const std::optional<Rect> ParentClip = EffectiveClip();

    const std::uint32_t VertBase = static_cast<std::uint32_t>(DrawList.Vertices.size());
    for (UIVertex const& Src : Segment.Vertices)
    {
        UIVertex V = Src;
        V.Position = B.TransformPoint(Src.Position);
        V.Tint = WithAlpha(Src.Tint, Opacity);
        DrawList.Vertices.push_back(V);
    }
    for (PaintSegment::Batch const& Batch : Segment.Batches)
    {
        // 包装空间裁剪 → 根空间; 按 IgnoreParentClip 与当前生效裁剪合成
        // (当前生效裁剪已含自身包装裁剪, 相交幂等).
        std::optional<Rect> RootClip =
            Batch.Clip ? std::optional<Rect>(TransformedBounds(B, *Batch.Clip)) : std::nullopt;
        std::optional<Rect> Effective;
        if (Batch.IgnoreParentClip)
        {
            Effective = RootClip;
        }
        else if (ParentClip && RootClip)
        {
            Effective = Intersect(*ParentClip, *RootClip);
        }
        else
        {
            Effective = ParentClip ? ParentClip : RootClip;
        }
        const std::uint32_t FirstIndex = static_cast<std::uint32_t>(DrawList.Indices.size());
        for (std::uint32_t I = 0; I < Batch.IndexCount; ++I)
        {
            DrawList.Indices.push_back(VertBase + Segment.Indices[Batch.FirstIndex + I]);
        }
        DrawList.Batches.push_back({FirstIndex, Batch.IndexCount, Batch.Texture, Effective});
    }
}

// ---- 批次追加 ----

void PaintContext::AppendMesh(std::span<UIVertex const> Vertices,
                              std::span<std::uint32_t const> Indices, TextureHandle Texture)
{
    if (Vertices.empty() || Indices.empty())
    {
        return;
    }
    // 分段记录(评审 P2-9): 换算到**包装空间** —— Rel = 当前变换 ∘ 包装基准逆.
    // 顶点/裁剪存包装空间, 重发射时按新的(含祖先)变换烘焙.
    if (SegmentOpen_)
    {
        Transform const Rel = WidgetGeometry::Invert(WrapperBase_).Compose(CurrentTransform());
        ClipEntry const& Entry = Clips.back();
        std::optional<Rect> WrapperClip =
            Entry.Local ? std::optional<Rect>(TransformedBounds(Rel, *Entry.Local)) : std::nullopt;
        if (!Segment_.Batches.empty() && Segment_.Batches.back().Texture == Texture &&
            Segment_.Batches.back().Clip == WrapperClip &&
            Segment_.Batches.back().IgnoreParentClip == Entry.IgnoreParent)
        {
            PaintSegment::Batch& B = Segment_.Batches.back();
            B.IndexCount += static_cast<std::uint32_t>(Indices.size());
        }
        else
        {
            PaintSegment::Batch B;
            B.Texture = Texture;
            B.Clip = WrapperClip;
            B.IgnoreParentClip = Entry.IgnoreParent;
            B.FirstIndex = static_cast<std::uint32_t>(Segment_.Indices.size());
            B.IndexCount = static_cast<std::uint32_t>(Indices.size());
            Segment_.Batches.push_back(B);
        }
        const std::uint32_t LocalBase = static_cast<std::uint32_t>(Segment_.Vertices.size());
        for (UIVertex const& Src : Vertices)
        {
            UIVertex V = Src;
            V.Position = Rel.TransformPoint(Src.Position);
            Segment_.Vertices.push_back(V);
        }
        for (std::uint32_t Index : Indices)
        {
            Segment_.Indices.push_back(LocalBase + Index);
        }
    }
    AppendMeshBaked(Vertices, Indices, Texture, EffectiveClip());
}

void PaintContext::AppendMeshBaked(std::span<UIVertex const> Vertices,
                                   std::span<std::uint32_t const> Indices,
                                   TextureHandle Texture, std::optional<Rect> RootClip)
{
    Transform const& T = CurrentTransform();
    const float Opacity = CurrentOpacity();
    const std::uint32_t Base = static_cast<std::uint32_t>(DrawList.Vertices.size());
    for (UIVertex const& Src : Vertices)
    {
        UIVertex V = Src;
        V.Position = T.TransformPoint(Src.Position);
        V.Tint = WithAlpha(Src.Tint, Opacity);
        DrawList.Vertices.push_back(V);
    }
    const bool SameBatch = !ForceBatchBreak_ && !DrawList.Batches.empty() &&
                           DrawList.Batches.back().Texture == Texture &&
                           DrawList.Batches.back().Clip == RootClip;
    ForceBatchBreak_ = false;
    if (SameBatch)
    {
        UIDrawBatch& Batch = DrawList.Batches.back();
        Batch.IndexCount += static_cast<std::uint32_t>(Indices.size());
        for (std::uint32_t Index : Indices)
        {
            DrawList.Indices.push_back(Base + Index);   // 顶点全局追加, 索引用全局基准
        }
        return;
    }
    UIDrawBatch Batch;
    Batch.FirstIndex = static_cast<std::uint32_t>(DrawList.Indices.size());
    Batch.IndexCount = static_cast<std::uint32_t>(Indices.size());
    Batch.Texture = Texture;
    Batch.Clip = RootClip;
    for (std::uint32_t Index : Indices)
    {
        DrawList.Indices.push_back(Base + Index);
    }
    DrawList.Batches.push_back(Batch);
}

// ---- 裁剪/变换/透明度栈 ----

void PaintContext::PushClip(Rect Rect_, bool IgnoreParentClip)
{
    // 烘焙为根空间 AABB; 与父裁剪相交(评审 P2-5: 顶点与裁剪同处根空间).
    const std::optional<Rect> Own = TransformedBounds(CurrentTransform(), Rect_);
    const std::optional<Rect> Parent = Clips.back().Effective;
    std::optional<Rect> Effective;
    if (IgnoreParentClip)
    {
        Effective = Own;   // 只被自身矩形裁剪(tooltip 越界绘制, §4.3)
    }
    else if (Parent && Own)
    {
        Effective = Intersect(*Parent, *Own);
    }
    else
    {
        Effective = Parent ? Parent : Own;
    }
    Clips.push_back({std::optional<Rect>{Rect_}, IgnoreParentClip, Effective});
}

void PaintContext::PopClip()
{
    CAELUM_ASSERT(Clips.size() > 1, "Clip stack underflow");
    Clips.pop_back();
}

void PaintContext::PushTransform(Transform const& Transform_)
{
    Transforms.push_back(CurrentTransform().Compose(Transform_));
}

void PaintContext::PopTransform()
{
    CAELUM_ASSERT(Transforms.size() > 1, "Transform stack underflow");
    Transforms.pop_back();
}

void PaintContext::PushOpacity(float Opacity)
{
    if (!std::isfinite(Opacity) || Opacity < 0 || Opacity > 1)
    {
        ThrowInvalidArgument("Opacity must be finite and within [0, 1]");
    }
    Opacities.push_back(CurrentOpacity() * Opacity);
}

void PaintContext::PopOpacity()
{
    CAELUM_ASSERT(Opacities.size() > 1, "Opacity stack underflow");
    Opacities.pop_back();
}

// ---- 图元 ----

void PaintContext::DrawLine(Point Start, Point End, Color Tint, float Thickness)
{
    ValidateThickness(Thickness);
    if (Start == End || Thickness <= 0)
    {
        return;
    }
    const Point Poly[2] = {Start, End};
    StrokePath(Poly, Tint, Thickness, false);
}

void PaintContext::DrawRect(Rect Rect_, Color Tint, float Thickness)
{
    StrokeRect(Rect_, Tint, Thickness);
}

void PaintContext::StrokeRect(Rect Rect_, Color Tint, float Thickness)
{
    ValidateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    const Point Poly[5] = {
        {Rect_.X, Rect_.Y}, {Rect_.X + Rect_.W, Rect_.Y}, {Rect_.X + Rect_.W, Rect_.Y + Rect_.H},
        {Rect_.X, Rect_.Y + Rect_.H}, {Rect_.X, Rect_.Y},
    };
    StrokePath(Poly, Tint, Thickness, false);
}

void PaintContext::FillRect(Rect Rect_, Color Tint)
{
    const UIVertex Vertices[4] = {
        {{Rect_.X, Rect_.Y}, {0, 0}, Tint},
        {{Rect_.X + Rect_.W, Rect_.Y}, {0, 0}, Tint},
        {{Rect_.X + Rect_.W, Rect_.Y + Rect_.H}, {0, 0}, Tint},
        {{Rect_.X, Rect_.Y + Rect_.H}, {0, 0}, Tint},
    };
    const std::uint32_t Indices[6] = {0, 1, 2, 0, 2, 3};
    AppendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::FillRoundedRect(Rect Rect_, float Radius, Color Tint)
{
    ValidateRadius(Radius);
    if (Radius <= 0)
    {
        FillRect(Rect_, Tint);
        return;
    }
    // 圆角矩形外轮廓(scratch 复用, 评审 P2-10).
    ScratchOutline_.clear();
    Radius = std::clamp(Radius, 0.0f, std::min(Rect_.W, Rect_.H) * 0.5f);
    if (Radius <= 1e-6f)
    {
        FillRect(Rect_, Tint);
        return;
    }
    const Point TL{Rect_.X + Radius, Rect_.Y + Radius};
    const Point TR{Rect_.X + Rect_.W - Radius, Rect_.Y + Radius};
    const Point BR{Rect_.X + Rect_.W - Radius, Rect_.Y + Rect_.H - Radius};
    const Point BL{Rect_.X + Radius, Rect_.Y + Rect_.H - Radius};
    auto Corner = [&](Point C, float StartAngle) {
        for (std::uint32_t I = 0; I <= kCornerSegments; ++I)
        {
            const float A = StartAngle + (kPi * 0.5f) * static_cast<float>(I) / kCornerSegments;
            ScratchOutline_.push_back({C.X + Radius * std::cos(A), C.Y + Radius * std::sin(A)});
        }
    };
    Corner(TR, -kPi * 0.5f);   // 右上: -90° → 0°
    Corner(BR, 0);             // 右下: 0° → 90°
    Corner(BL, kPi * 0.5f);    // 左下: 90° → 180°
    Corner(TL, kPi);           // 左上: 180° → 270°

    // 凸多边形三角扇(中心 = 外轮廓质心近似, 圆角凸轮廓对凸扇成立).
    ScratchVertices_.clear();
    ScratchIndices_.clear();
    Point Center{0, 0};
    for (Point P : ScratchOutline_)
    {
        Center.X += P.X;
        Center.Y += P.Y;
    }
    Center.X /= static_cast<float>(ScratchOutline_.size());
    Center.Y /= static_cast<float>(ScratchOutline_.size());
    ScratchVertices_.push_back({Center, {0, 0}, Tint});
    for (Point P : ScratchOutline_)
    {
        ScratchVertices_.push_back({P, {0, 0}, Tint});
    }
    for (std::size_t I = 1; I + 1 <= ScratchOutline_.size(); ++I)
    {
        ScratchIndices_.push_back(0);
        ScratchIndices_.push_back(static_cast<std::uint32_t>(I));
        ScratchIndices_.push_back(static_cast<std::uint32_t>(I % ScratchOutline_.size() + 1));
    }
    AppendMesh(ScratchVertices_, ScratchIndices_, TextureHandle{});
}

void PaintContext::StrokeRoundedRect(Rect Rect_, float Radius, Color Tint, float Thickness)
{
    ValidateRadius(Radius);
    ValidateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    ScratchOutline_.clear();
    Radius = std::clamp(Radius, 0.0f, std::min(Rect_.W, Rect_.H) * 0.5f);
    if (Radius <= 1e-6f)
    {
        StrokeRect(Rect_, Tint, Thickness);
        return;
    }
    const Point TL{Rect_.X + Radius, Rect_.Y + Radius};
    const Point TR{Rect_.X + Rect_.W - Radius, Rect_.Y + Radius};
    const Point BR{Rect_.X + Rect_.W - Radius, Rect_.Y + Rect_.H - Radius};
    const Point BL{Rect_.X + Radius, Rect_.Y + Rect_.H - Radius};
    auto Corner = [&](Point C, float StartAngle) {
        for (std::uint32_t I = 0; I <= kCornerSegments; ++I)
        {
            const float A = StartAngle + (kPi * 0.5f) * static_cast<float>(I) / kCornerSegments;
            ScratchOutline_.push_back({C.X + Radius * std::cos(A), C.Y + Radius * std::sin(A)});
        }
    };
    Corner(TR, -kPi * 0.5f);
    Corner(BR, 0);
    Corner(BL, kPi * 0.5f);
    Corner(TL, kPi);
    StrokePath(ScratchOutline_, Tint, Thickness, true);
}

void PaintContext::FillCircle(Point Center, float Radius, Color Tint)
{
    ValidateRadius(Radius);
    if (Radius <= 0)
    {
        return;
    }
    ScratchVertices_.clear();
    ScratchIndices_.clear();
    ScratchVertices_.push_back({Center, {0, 0}, Tint});
    for (std::uint32_t I = 0; I <= kCircleSegments; ++I)
    {
        const float A = 2.0f * kPi * static_cast<float>(I) / kCircleSegments;
        ScratchVertices_.push_back({{Center.X + Radius * std::cos(A), Center.Y + Radius * std::sin(A)},
                                    {0, 0}, Tint});
    }
    for (std::uint32_t I = 1; I <= kCircleSegments; ++I)
    {
        ScratchIndices_.push_back(0);
        ScratchIndices_.push_back(I);
        ScratchIndices_.push_back(I + 1);
    }
    AppendMesh(ScratchVertices_, ScratchIndices_, TextureHandle{});
}

void PaintContext::StrokeCircle(Point Center, float Radius, Color Tint, float Thickness)
{
    ValidateRadius(Radius);
    ValidateThickness(Thickness);
    if (Radius <= 0 || Thickness <= 0)
    {
        return;
    }
    ScratchOutline_.clear();
    for (std::uint32_t I = 0; I < kCircleSegments; ++I)
    {
        const float A = 2.0f * kPi * static_cast<float>(I) / kCircleSegments;
        ScratchOutline_.push_back({Center.X + Radius * std::cos(A), Center.Y + Radius * std::sin(A)});
    }
    StrokePath(ScratchOutline_, Tint, Thickness, true);
}

void PaintContext::DrawPoint(Point Position, Color Tint, float Thickness)
{
    ValidateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    FillCircle(Position, Thickness * 0.5f, Tint);
}

void PaintContext::FillPath(std::span<Point const> Points, Color Tint)
{
    if (Points.size() < 3)
    {
        return;
    }
    ScratchVertices_.clear();
    ScratchIndices_.clear();
    ScratchVertices_.reserve(Points.size());
    ScratchIndices_.reserve((Points.size() - 2) * 3);
    for (Point P : Points)
    {
        ScratchVertices_.push_back({P, {0, 0}, Tint});
    }
    for (std::size_t I = 1; I + 1 < Points.size(); ++I)
    {
        ScratchIndices_.push_back(0);
        ScratchIndices_.push_back(static_cast<std::uint32_t>(I));
        ScratchIndices_.push_back(static_cast<std::uint32_t>(I + 1));
    }
    AppendMesh(ScratchVertices_, ScratchIndices_, TextureHandle{});
}

void PaintContext::StrokePath(std::span<Point const> Points, Color Tint, float Thickness, bool Closed)
{
    ValidateThickness(Thickness);
    if (Points.size() < 2 || Thickness <= 0)
    {
        return;
    }
    const float Half = Thickness * 0.5f;
    ScratchVertices_.clear();
    ScratchIndices_.clear();
    const std::size_t SegmentCount = Closed && Points.size() > 2 ? Points.size() : Points.size() - 1;
    ScratchVertices_.reserve(SegmentCount * 4);
    ScratchIndices_.reserve(SegmentCount * 6);

    auto EmitSegment = [&](Point A, Point B) {
        float Dx = B.X - A.X, Dy = B.Y - A.Y;
        const float Len = std::sqrt(Dx * Dx + Dy * Dy);
        if (Len <= 1e-6f)
        {
            return;
        }
        const float Nx = -Dy / Len, Ny = Dx / Len;
        const Point P0{A.X + Nx * Half, A.Y + Ny * Half};
        const Point P1{A.X - Nx * Half, A.Y - Ny * Half};
        const Point P2{B.X - Nx * Half, B.Y - Ny * Half};
        const Point P3{B.X + Nx * Half, B.Y + Ny * Half};
        const std::uint32_t Base = static_cast<std::uint32_t>(ScratchVertices_.size());
        const Point UV{0, 0};
        ScratchVertices_.push_back({P0, UV, Tint});
        ScratchVertices_.push_back({P1, UV, Tint});
        ScratchVertices_.push_back({P2, UV, Tint});
        ScratchVertices_.push_back({P3, UV, Tint});
        ScratchIndices_.insert(ScratchIndices_.end(), {Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
    };

    for (std::size_t I = 0; I + 1 < Points.size(); ++I)
    {
        EmitSegment(Points[I], Points[I + 1]);
    }
    if (Closed && Points.size() > 2)
    {
        EmitSegment(Points.back(), Points.front());
    }
    if (!ScratchVertices_.empty())
    {
        AppendMesh(ScratchVertices_, ScratchIndices_, TextureHandle{});
    }
}

void PaintContext::DrawImage(TextureHandle Texture, Rect Destination, Rect SourceUV, Color Tint)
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
    const std::uint32_t Indices[6] = {0, 1, 2, 0, 2, 3};
    AppendMesh(Vertices, Indices, Texture);
}

} // namespace caelum::ui
