// Grid.cpp — 网格面板实现(Auto/Fixed/Star 轨道求解 + 跨度排布).

#include <caelum/widgets/Grid.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

namespace {

// Auto 轨道数上限(空定义按内容自动推导时的安全阀).
constexpr size_t MaxAutoTracks = 64;

// 有效轨道数(定义空 → 按内容自动推导).
size_t effectiveTrackCount(std::vector<GridTrack> const& Definitions, size_t ContentMax) {
    return Definitions.empty() ? std::min(ContentMax, MaxAutoTracks) : Definitions.size();
}

GridTrack trackAt(std::vector<GridTrack> const& Definitions, size_t Index) {
    if (Index < Definitions.size()) {
        return Definitions[Index];
    }
    return {ETrackMode::Auto, 0, 1.0f};   // 越界缺省: Auto
}

} // namespace

void Grid::setRowDefinitions(std::vector<GridTrack> Value)
{
    if (Rows == Value)
    {
        return;
    }
    Rows = std::move(Value);
    invalidate(EInvalidationReason::IVisual);
}

void Grid::setColumnDefinitions(std::vector<GridTrack> Value)
{
    if (Columns == Value)
    {
        return;
    }
    Columns = std::move(Value);
    invalidate(EInvalidationReason::IVisual);
}

void Grid::setRowGap(float Value)
{
    Value = std::max(0.0f, Value);
    if (RowGap == Value)
    {
        return;
    }
    RowGap = Value;
    invalidate(EInvalidationReason::IVisual);
}

void Grid::setColumnGap(float Value)
{
    Value = std::max(0.0f, Value);
    if (ColumnGap == Value)
    {
        return;
    }
    ColumnGap = Value;
    invalidate(EInvalidationReason::IVisual);
}

std::unique_ptr<PanelSlot> Grid::createSlot(std::unique_ptr<Widget> Child)
{
    return std::make_unique<GridSlot>(*this, std::move(Child));
}

GridSlot& Grid::addChildToGrid(std::unique_ptr<Widget> Child)
{
    return static_cast<GridSlot&>(addSlot(std::move(Child)));
}

std::vector<std::string> Grid::validateStructure()
{
    std::vector<std::string> Errors;
    // 单元格占用位图(行列按内容上限 + 定义).
    size_t MaxRow = Rows.size();
    size_t MaxCol = Columns.size();
    for (size_t I = 0; I < slotCount(); ++I)
    {
        if (auto* Slot = dynamic_cast<GridSlot*>(&slot(I)))
        {
            MaxRow = std::max(MaxRow, static_cast<size_t>(Slot->row() + Slot->rowSpan()));
            MaxCol = std::max(MaxCol, static_cast<size_t>(Slot->column() + Slot->columnSpan()));
        }
    }
    MaxRow = std::min(MaxRow, MaxAutoTracks);
    MaxCol = std::min(MaxCol, MaxAutoTracks);
    std::vector<uint8_t> Occupied(MaxRow * MaxCol, 0);
    for (size_t I = 0; I < slotCount(); ++I)
    {
        auto* Slot = dynamic_cast<GridSlot*>(&slot(I));
        if (!Slot)
        {
            continue;
        }
        if (Slot->row() < 0 || Slot->column() < 0 || Slot->rowSpan() < 1 || Slot->columnSpan() < 1)
        {
            Errors.push_back("grid: 行列号/跨度非法(负值或跨度 < 1)");
            continue;
        }
        if (static_cast<size_t>(Slot->row()) >= MaxRow || static_cast<size_t>(Slot->column()) >= MaxCol)
        {
            Errors.push_back("grid: 行列越界(row=" + std::to_string(Slot->row()) +
                             ", column=" + std::to_string(Slot->column()) + ")");
            continue;
        }
        if (static_cast<size_t>(Slot->row() + Slot->rowSpan()) > MaxRow ||
            static_cast<size_t>(Slot->column() + Slot->columnSpan()) > MaxCol)
        {
            Errors.push_back("grid: span 越界");
            continue;
        }
        for (int32_t R = Slot->row(); R < Slot->row() + Slot->rowSpan(); ++R)
        {
            for (int32_t C = Slot->column(); C < Slot->column() + Slot->columnSpan(); ++C)
            {
                size_t const Cell = static_cast<size_t>(R) * MaxCol + static_cast<size_t>(C);
                if (Occupied[Cell])
                {
                    Errors.push_back("grid: 单元格重叠(row=" + std::to_string(R) +
                                     ", column=" + std::to_string(C) + ")");
                }
                Occupied[Cell] = 1;
            }
        }
    }
    return Errors;
}

Grid::TrackLayout Grid::computeTracks(std::vector<GridTrack> const& Definitions, float Available,
                                      float Gap, std::span<float const> Measured) const
{
    TrackLayout Out;
    size_t const Count = effectiveTrackCount(Definitions, Measured.size());
    Out.Offsets.assign(Count, 0);
    Out.Sizes.assign(Count, 0);
    if (Count == 0)
    {
        return Out;
    }
    // 第一遍: Auto/Fixed.
    float FixedTotal = 0;
    float StarWeightTotal = 0;
    for (size_t I = 0; I < Count; ++I)
    {
        GridTrack const Track = trackAt(Definitions, I);
        switch (Track.Mode)
        {
            case ETrackMode::Fixed:
                Out.Sizes[I] = std::max(0.0f, Track.Size);
                FixedTotal += Out.Sizes[I];
                break;
            case ETrackMode::Auto:
                Out.Sizes[I] = I < Measured.size() ? Measured[I] : 0.0f;
                FixedTotal += Out.Sizes[I];
                break;
            case ETrackMode::Star:
                StarWeightTotal += std::max(0.0f, Track.Weight);
                break;
        }
    }
    // 第二遍: Star 均分剩余.
    float const GapTotal = Gap * static_cast<float>(Count > 0 ? Count - 1 : 0);
    float const Remainder = std::max(0.0f, Available - FixedTotal - GapTotal);
    for (size_t I = 0; I < Count; ++I)
    {
        GridTrack const Track = trackAt(Definitions, I);
        if (Track.Mode == ETrackMode::Star && StarWeightTotal > 0)
        {
            Out.Sizes[I] = Remainder * std::max(0.0f, Track.Weight) / StarWeightTotal;
        }
    }
    // 偏移.
    float Offset = 0;
    for (size_t I = 0; I < Count; ++I)
    {
        Out.Offsets[I] = Offset;
        Offset += Out.Sizes[I] + Gap;
    }
    return Out;
}

Vec2f Grid::onMeasure(MeasureConstraints Constraints) const
{
    // 内容最大值(Auto 轨道测量的输入).
    size_t MaxRow = 1, MaxCol = 1;
    for (size_t I = 0; I < slotCount(); ++I)
    {
        if (auto* Slot = dynamic_cast<GridSlot const*>(&slot(I)))
        {
            MaxRow = std::max(MaxRow, static_cast<size_t>(Slot->row() + Slot->rowSpan()));
            MaxCol = std::max(MaxCol, static_cast<size_t>(Slot->column() + Slot->columnSpan()));
        }
    }
    RowMeasured.assign(MaxRow, 0);
    ColumnMeasured.assign(MaxCol, 0);
    for (size_t I = 0; I < slotCount(); ++I)
    {
        auto* Slot = dynamic_cast<GridSlot const*>(&slot(I));
        if (!Slot || !Slot->child())
        {
            continue;
        }
        Vec2f const Size = Slot->child()->measure(
            {0, Constraints.MaxW, 0, Constraints.MaxH});
        if (Slot->rowSpan() == 1)
        {
            RowMeasured[static_cast<size_t>(Slot->row())] =
                std::max(RowMeasured[static_cast<size_t>(Slot->row())], Size.y());
        }
        if (Slot->columnSpan() == 1)
        {
            ColumnMeasured[static_cast<size_t>(Slot->column())] =
                std::max(ColumnMeasured[static_cast<size_t>(Slot->column())], Size.x());
        }
    }
    TrackLayout const RowLayout = computeTracks(Rows, Constraints.MaxH, RowGap, RowMeasured);
    TrackLayout const ColLayout = computeTracks(Columns, Constraints.MaxW, ColumnGap, ColumnMeasured);
    float Width = 0, Height = 0;
    for (float S : ColLayout.Sizes) Width += S;
    for (float S : RowLayout.Sizes) Height += S;
    Width += ColumnGap * static_cast<float>(ColLayout.Sizes.size() > 0 ? ColLayout.Sizes.size() - 1 : 0);
    Height += RowGap * static_cast<float>(RowLayout.Sizes.size() > 0 ? RowLayout.Sizes.size() - 1 : 0);
    return {Width, Height};
}

void Grid::arrangeChildren(Rect Content)
{
    size_t MaxRow = 1, MaxCol = 1;
    for (size_t I = 0; I < slotCount(); ++I)
    {
        if (auto* Slot = dynamic_cast<GridSlot*>(&slot(I)))
        {
            MaxRow = std::max(MaxRow, static_cast<size_t>(Slot->row() + Slot->rowSpan()));
            MaxCol = std::max(MaxCol, static_cast<size_t>(Slot->column() + Slot->columnSpan()));
        }
    }
    RowMeasured.assign(MaxRow, 0);
    ColumnMeasured.assign(MaxCol, 0);
    for (size_t I = 0; I < slotCount(); ++I)
    {
        auto* Slot = dynamic_cast<GridSlot*>(&slot(I));
        if (!Slot || !Slot->child())
        {
            continue;
        }
        Vec2f const Size = Slot->child()->measure({0, Content.W, 0, Content.H});
        if (Slot->rowSpan() == 1)
        {
            RowMeasured[static_cast<size_t>(Slot->row())] =
                std::max(RowMeasured[static_cast<size_t>(Slot->row())], Size.y());
        }
        if (Slot->columnSpan() == 1)
        {
            ColumnMeasured[static_cast<size_t>(Slot->column())] =
                std::max(ColumnMeasured[static_cast<size_t>(Slot->column())], Size.x());
        }
    }
    TrackLayout const RowLayout = computeTracks(Rows, Content.H, RowGap, RowMeasured);
    TrackLayout const ColLayout = computeTracks(Columns, Content.W, ColumnGap, ColumnMeasured);
    for (size_t I = 0; I < slotCount(); ++I)
    {
        auto* Slot = dynamic_cast<GridSlot*>(&slot(I));
        if (!Slot || !Slot->child())
        {
            continue;
        }
        auto TrackSize = [](TrackLayout const& Layout, int32_t Start, int32_t Span, float Gap) {
            float Size = 0;
            if (Start < 0 || static_cast<size_t>(Start) >= Layout.Offsets.size())
            {
                return 0.0f;
            }
            float const Begin = Layout.Offsets[static_cast<size_t>(Start)];
            size_t const End = std::min(Layout.Offsets.size(),
                                        static_cast<size_t>(Start) + static_cast<size_t>(Span));
            float const LastEnd = End > 0 ? Layout.Offsets[End - 1] +
                                                Layout.Sizes[End - 1] : Begin;
            return LastEnd - Begin;
        };
        float const X = Content.X + (static_cast<size_t>(Slot->column()) < ColLayout.Offsets.size()
                                         ? ColLayout.Offsets[static_cast<size_t>(Slot->column())] : 0);
        float const Y = Content.Y + (static_cast<size_t>(Slot->row()) < RowLayout.Offsets.size()
                                         ? RowLayout.Offsets[static_cast<size_t>(Slot->row())] : 0);
        float const W = TrackSize(ColLayout, Slot->column(), Slot->columnSpan(), ColumnGap);
        float const H = TrackSize(RowLayout, Slot->row(), Slot->rowSpan(), RowGap);
        Slot->arrange({X, Y, W, H});
    }
}

} // namespace caelum::ui
