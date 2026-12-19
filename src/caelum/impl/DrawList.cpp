#include <caelum/DrawList.hpp>

#include <caelum/Error.hpp>

#include <cmath>
#include <limits>

namespace caelum::ui {

void UIDrawList::validate() const
{
    const auto Limit = std::numeric_limits<uint32_t>::max();
    if (Vertices.size() > Limit || Indices.size() > Limit)
    {
        throwInvalidArgument("Draw list exceeds 32-bit addressing limits");
    }
    for (UIVertex const& V : Vertices)
    {
        if (!std::isfinite(V.Position.x()) || !std::isfinite(V.Position.y()) ||
            !std::isfinite(V.UV.x()) || !std::isfinite(V.UV.y()) ||
            !std::isfinite(V.Tint.r()) || !std::isfinite(V.Tint.g()) ||
            !std::isfinite(V.Tint.b()) || !std::isfinite(V.Tint.a()))
        {
            throwInvalidArgument("Draw list vertices must be finite");
        }
    }
    if (Indices.size() % 3 != 0)
    {
        throwInvalidArgument("Draw list indices must describe triangles");
    }
    for (uint32_t Index : Indices)
    {
        if (Index >= Vertices.size())
        {
            throwInvalidArgument("Draw list index is out of bounds");
        }
    }
    size_t NextIndex = 0;
    for (UIDrawBatch const& Batch : Batches)
    {
        if (Batch.FirstIndex != NextIndex || Batch.IndexCount == 0 ||
            Batch.IndexCount % 3 != 0 || Batch.FirstIndex > Indices.size() ||
            Batch.IndexCount > Indices.size() - Batch.FirstIndex)
        {
            throwInvalidArgument("Draw batches must cover contiguous nonempty triangle ranges");
        }
        if (Batch.Clip)
        {
            Rect const& Clip = *Batch.Clip;
            if (!std::isfinite(Clip.X) || !std::isfinite(Clip.Y) ||
                !std::isfinite(Clip.W) || !std::isfinite(Clip.H) ||
                Clip.W < 0 || Clip.H < 0 ||
                !std::isfinite(Clip.X + Clip.W) || !std::isfinite(Clip.Y + Clip.H))
            {
                throwInvalidArgument("Draw batch clip must have finite nonnegative extents");
            }
        }
        NextIndex += Batch.IndexCount;
    }
    if (NextIndex != Indices.size())
    {
        throwInvalidArgument("Draw batches must cover all indices");
    }
}

} // namespace caelum::ui
