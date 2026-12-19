#include <caelum/ui/DrawList.hpp>

#include <caelum/Core/Error.hpp>

#include <cmath>
#include <limits>

namespace caelum::ui {

void UIDrawList::Validate() const
{
    const auto Limit = std::numeric_limits<std::uint32_t>::max();
    if (Vertices.size() > Limit || Indices.size() > Limit)
    {
        ThrowInvalidArgument("Draw list exceeds 32-bit addressing limits");
    }
    for (UIVertex const& V : Vertices)
    {
        if (!std::isfinite(V.Position.X) || !std::isfinite(V.Position.Y) ||
            !std::isfinite(V.UV.X) || !std::isfinite(V.UV.Y) ||
            !std::isfinite(V.Tint.R) || !std::isfinite(V.Tint.G) ||
            !std::isfinite(V.Tint.B) || !std::isfinite(V.Tint.A))
        {
            ThrowInvalidArgument("Draw list vertices must be finite");
        }
    }
    if (Indices.size() % 3 != 0)
    {
        ThrowInvalidArgument("Draw list indices must describe triangles");
    }
    for (std::uint32_t Index : Indices)
    {
        if (Index >= Vertices.size())
        {
            ThrowInvalidArgument("Draw list index is out of bounds");
        }
    }
    std::size_t NextIndex = 0;
    for (UIDrawBatch const& Batch : Batches)
    {
        if (Batch.FirstIndex != NextIndex || Batch.IndexCount == 0 ||
            Batch.IndexCount % 3 != 0 || Batch.FirstIndex > Indices.size() ||
            Batch.IndexCount > Indices.size() - Batch.FirstIndex)
        {
            ThrowInvalidArgument("Draw batches must cover contiguous nonempty triangle ranges");
        }
        if (Batch.Clip)
        {
            Rect const& Clip = *Batch.Clip;
            if (!std::isfinite(Clip.X) || !std::isfinite(Clip.Y) ||
                !std::isfinite(Clip.W) || !std::isfinite(Clip.H) ||
                Clip.W < 0 || Clip.H < 0 ||
                !std::isfinite(Clip.X + Clip.W) || !std::isfinite(Clip.Y + Clip.H))
            {
                ThrowInvalidArgument("Draw batch clip must have finite nonnegative extents");
            }
        }
        NextIndex += Batch.IndexCount;
    }
    if (NextIndex != Indices.size())
    {
        ThrowInvalidArgument("Draw batches must cover all indices");
    }
}

} // namespace caelum::ui
