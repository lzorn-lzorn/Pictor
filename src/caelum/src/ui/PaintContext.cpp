// PaintContext.cpp — 图元网格生成 + 三类栈烘焙.
//
// 实心图元约定: 纯色(TextureHandle{0})批次, UV 全零; 顶点色在 append 时
// 烘焙当前变换(位置)与透明度(Tint.A)。

#include <caelum/ui/PaintContext.hpp>

#include <caelum/Core/Error.hpp>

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

// 圆角矩形外轮廓点集(逆时针, 含四角圆弧; 供填充扇与描边折线共用).
std::vector<Point> RoundedRectOutline(Rect R, float Radius)
{
    Radius = std::clamp(Radius, 0.0f, std::min(R.W, R.H) * 0.5f);
    std::vector<Point> Out;
    if (Radius <= 1e-6f)
    {
        Out = {{R.X, R.Y}, {R.X + R.W, R.Y}, {R.X + R.W, R.Y + R.H}, {R.X, R.Y + R.H}};
        return Out;
    }
    // 四角圆心.
    const Point TL{R.X + Radius, R.Y + Radius};
    const Point TR{R.X + R.W - Radius, R.Y + Radius};
    const Point BR{R.X + R.W - Radius, R.Y + R.H - Radius};
    const Point BL{R.X + Radius, R.Y + R.H - Radius};
    auto Corner = [&](Point C, float StartAngle) {
        for (std::uint32_t I = 0; I <= kCornerSegments; ++I)
        {
            const float A = StartAngle + (kPi * 0.5f) * static_cast<float>(I) / kCornerSegments;
            Out.push_back({C.X + Radius * std::cos(A), C.Y + Radius * std::sin(A)});
        }
    };
    Corner(TR, -kPi * 0.5f);   // 右上: -90° → 0°
    Corner(BR, 0);             // 右下: 0° → 90°
    Corner(BL, kPi * 0.5f);    // 左下: 90° → 180°
    Corner(TL, kPi);           // 左上: 180° → 270°
    return Out;
}

} // namespace

PaintContext::PaintContext(UIDrawList& DrawList, IUIRenderer* Renderer)
    : DrawList(DrawList), Renderer(Renderer)
{
}

std::optional<Rect> PaintContext::EffectiveClip() const noexcept
{
    return Clips.back();
}

Transform const& PaintContext::CurrentTransform() const noexcept
{
    return Transforms.back();
}

float PaintContext::CurrentOpacity() const noexcept
{
    return Opacities.back();
}

void PaintContext::AppendMesh(std::span<UIVertex const> Vertices,
                              std::span<std::uint32_t const> Indices, TextureHandle Texture)
{
    if (Vertices.empty() || Indices.empty())
    {
        return;
    }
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
    const std::optional<Rect> Clip = EffectiveClip();
    const bool SameBatch = !DrawList.Batches.empty() &&
                           DrawList.Batches.back().Texture == Texture &&
                           DrawList.Batches.back().Clip == Clip;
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
    Batch.Clip = Clip;
    for (std::uint32_t Index : Indices)
    {
        DrawList.Indices.push_back(Base + Index);
    }
    DrawList.Batches.push_back(Batch);
}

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
    const std::vector<Point> Outline = RoundedRectOutline(Rect_, Radius);
    // 凸多边形三角扇(中心 = 外轮廓质心近似, 圆角凸轮廓对凸扇成立).
    std::vector<UIVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    Point Center{0, 0};
    for (Point P : Outline)
    {
        Center.X += P.X;
        Center.Y += P.Y;
    }
    Center.X /= static_cast<float>(Outline.size());
    Center.Y /= static_cast<float>(Outline.size());
    Vertices.push_back({Center, {0, 0}, Tint});
    for (Point P : Outline)
    {
        Vertices.push_back({P, {0, 0}, Tint});
    }
    for (std::size_t I = 1; I + 1 <= Outline.size(); ++I)
    {
        Indices.push_back(0);
        Indices.push_back(static_cast<std::uint32_t>(I));
        Indices.push_back(static_cast<std::uint32_t>(I % Outline.size() + 1));
    }
    AppendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::StrokeRoundedRect(Rect Rect_, float Radius, Color Tint, float Thickness)
{
    ValidateRadius(Radius);
    ValidateThickness(Thickness);
    if (Thickness <= 0)
    {
        return;
    }
    const std::vector<Point> Outline = RoundedRectOutline(Rect_, Radius);
    StrokePath(Outline, Tint, Thickness, true);
}

void PaintContext::FillCircle(Point Center, float Radius, Color Tint)
{
    ValidateRadius(Radius);
    if (Radius <= 0)
    {
        return;
    }
    std::vector<UIVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    Vertices.push_back({Center, {0, 0}, Tint});
    for (std::uint32_t I = 0; I <= kCircleSegments; ++I)
    {
        const float A = 2.0f * kPi * static_cast<float>(I) / kCircleSegments;
        Vertices.push_back({{Center.X + Radius * std::cos(A), Center.Y + Radius * std::sin(A)},
                            {0, 0}, Tint});
    }
    for (std::uint32_t I = 1; I <= kCircleSegments; ++I)
    {
        Indices.push_back(0);
        Indices.push_back(I);
        Indices.push_back(I + 1);
    }
    AppendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::StrokeCircle(Point Center, float Radius, Color Tint, float Thickness)
{
    ValidateRadius(Radius);
    ValidateThickness(Thickness);
    if (Radius <= 0 || Thickness <= 0)
    {
        return;
    }
    std::vector<Point> Poly;
    for (std::uint32_t I = 0; I < kCircleSegments; ++I)
    {
        const float A = 2.0f * kPi * static_cast<float>(I) / kCircleSegments;
        Poly.push_back({Center.X + Radius * std::cos(A), Center.Y + Radius * std::sin(A)});
    }
    StrokePath(Poly, Tint, Thickness, true);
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
    std::vector<UIVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    Vertices.reserve(Points.size());
    Indices.reserve((Points.size() - 2) * 3);
    for (Point P : Points)
    {
        Vertices.push_back({P, {0, 0}, Tint});
    }
    for (std::size_t I = 1; I + 1 < Points.size(); ++I)
    {
        Indices.push_back(0);
        Indices.push_back(static_cast<std::uint32_t>(I));
        Indices.push_back(static_cast<std::uint32_t>(I + 1));
    }
    AppendMesh(Vertices, Indices, TextureHandle{});
}

void PaintContext::StrokePath(std::span<Point const> Points, Color Tint, float Thickness, bool Closed)
{
    ValidateThickness(Thickness);
    if (Points.size() < 2 || Thickness <= 0)
    {
        return;
    }
    const float Half = Thickness * 0.5f;
    std::vector<UIVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    const std::size_t SegmentCount = Closed && Points.size() > 2 ? Points.size() : Points.size() - 1;
    Vertices.reserve(SegmentCount * 4);
    Indices.reserve(SegmentCount * 6);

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
        const std::uint32_t Base = static_cast<std::uint32_t>(Vertices.size());
        const Point UV{0, 0};
        Vertices.push_back({P0, UV, Tint});
        Vertices.push_back({P1, UV, Tint});
        Vertices.push_back({P2, UV, Tint});
        Vertices.push_back({P3, UV, Tint});
        Indices.insert(Indices.end(), {Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
    };

    for (std::size_t I = 0; I + 1 < Points.size(); ++I)
    {
        EmitSegment(Points[I], Points[I + 1]);
    }
    if (Closed && Points.size() > 2)
    {
        EmitSegment(Points.back(), Points.front());
    }
    if (!Vertices.empty())
    {
        AppendMesh(Vertices, Indices, TextureHandle{});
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

void PaintContext::PushClip(Rect Rect_, bool IgnoreParentClip)
{
    const std::optional<Rect> Effective = IgnoreParentClip ? std::nullopt : std::optional<Rect>(Rect_);
    Clips.push_back(Effective);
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

} // namespace caelum::ui
