// FlexibleLayout.cpp — 参考实现 FlexibleLayout.cpp 的直译(测量约束升级 +
// Collapsed 跳过, §3.2b/§2.1).

#include <caelum/ui/FlexibleLayout.hpp>

#include <caelum/ui/Slot.hpp>
#include <caelum/ui/Widget.hpp>

#include <caelum/Core/Error.hpp>

#include <algorithm>
#include <cmath>

namespace caelum::ui {

bool FlexibleLayout::IsHorizontal() const noexcept
{
    return Direction == EFlexDirection::Row || Direction == EFlexDirection::RowReverse;
}

bool FlexibleLayout::IsReverse() const noexcept
{
    return Direction == EFlexDirection::RowReverse || Direction == EFlexDirection::ColumnReverse;
}

void FlexibleLayout::Validate() const
{
    if (!std::isfinite(Spacing) || Spacing < 0)
    {
        ThrowInvalidArgument("Flex spacing must be finite and nonnegative");
    }
}

namespace {

// 跳过 Collapsed 子项(§2.1: Collapsed 不参与布局).
bool Participates(Widget const* Child)
{
    return Child && Child->GetVisibility() != EVisibility::Collapsed;
}

struct FlexItem
{
    Widget* Child;
    float Basis;
    float CrossNatural;
    float MainMargin;
    float CrossMargin;
    float MainLeadMargin;
    float CrossLeadMargin;
    float Grow;
    float Shrink;
    ECrossAxisAlignment Align;
};

} // namespace

Vec2f FlexibleLayout::Measure(std::vector<FlexibleSlot const*> const& Slots,
                              MeasureConstraints Constraints) const
{
    const bool Horizontal = IsHorizontal();

    float Main = 0;
    float Cross = 0;
    std::size_t Count = 0;

    for (FlexibleSlot const* Slot : Slots)
    {
        if (!Slot)
        {
            continue;
        }
        Widget const* Child = Slot->GetChild();
        if (!Participates(Child))
        {
            continue;
        }

        const Vec2f Desired = Child->Measure(Constraints);
        Margin const& Margin_ = Slot->GetMargin();

        const float ChildMain = Horizontal ? Desired.X : Desired.Y;
        const float ChildCross = Horizontal ? Desired.Y : Desired.X;
        const float Basis = Slot->GetFlexBasis() > 0 ? Slot->GetFlexBasis() : ChildMain;
        const float MainMargin = Horizontal ? Margin_.L + Margin_.R : Margin_.T + Margin_.B;
        const float CrossMargin = Horizontal ? Margin_.T + Margin_.B : Margin_.L + Margin_.R;

        Main += Basis + MainMargin;
        Cross = std::max(Cross, ChildCross + CrossMargin);
        ++Count;
    }

    if (Count > 1)
    {
        Main += Spacing * static_cast<float>(Count - 1);
    }

    return Horizontal ? Vec2f{Main, Cross} : Vec2f{Cross, Main};
}

void FlexibleLayout::Arrange(std::vector<FlexibleSlot*> const& Slots, Rect Content) const
{
    ValidateLayoutBounds(Content);

    const bool Horizontal = IsHorizontal();
    const bool Reverse = IsReverse();

    const float MainOrigin = Horizontal ? Content.X : Content.Y;
    const float CrossOrigin = Horizontal ? Content.Y : Content.X;
    const float MainTotal = Horizontal ? Content.W : Content.H;
    const float CrossTotal = Horizontal ? Content.H : Content.W;

    std::vector<FlexItem> Items;
    Items.reserve(Slots.size());
    for (FlexibleSlot* Slot : Slots)
    {
        if (!Slot)
        {
            continue;
        }
        Widget* Child = Slot->GetChild();
        if (!Participates(Child))
        {
            continue;
        }

        const Vec2f Available = Horizontal ? Vec2f{MainTotal, CrossTotal} : Vec2f{CrossTotal, MainTotal};
        const Vec2f Desired = Child->Measure({0, Available.X, 0, Available.Y});
        Margin const& Margin_ = Slot->GetMargin();

        const float ChildMain = Horizontal ? Desired.X : Desired.Y;
        const float ChildCross = Horizontal ? Desired.Y : Desired.X;
        const float Basis = Slot->GetFlexBasis() > 0 ? Slot->GetFlexBasis() : ChildMain;

        const float MainLeadMargin = Horizontal ? Margin_.L : Margin_.T;
        const float MainTrailMargin = Horizontal ? Margin_.R : Margin_.B;
        const float CrossLeadMargin = Horizontal ? Margin_.T : Margin_.L;
        const float CrossTrailMargin = Horizontal ? Margin_.B : Margin_.R;

        Items.push_back(FlexItem{
            Child,
            Basis,
            ChildCross,
            MainLeadMargin + MainTrailMargin,
            CrossLeadMargin + CrossTrailMargin,
            MainLeadMargin,
            CrossLeadMargin,
            Slot->GetFlexGrow(),
            Slot->GetFlexShrink(),
            Slot->GetAlignSelf().value_or(CrossAxisAlignment),
        });
    }

    const std::size_t N = Items.size();
    if (N == 0)
    {
        return;
    }

    // 主轴: 自然尺寸、剩余空间与 grow/shrink 分配.
    float NaturalMain = 0;
    float TotalGrow = 0;
    for (FlexItem const& I : Items)
    {
        NaturalMain += I.Basis + I.MainMargin;
        TotalGrow += I.Grow;
    }
    NaturalMain += Spacing * static_cast<float>(N - 1);

    float Free = MainTotal - NaturalMain;
    if (Free > 0 && TotalGrow > 0)
    {
        for (FlexItem& I : Items)
        {
            if (I.Grow > 0)
            {
                I.Basis += Free * (I.Grow / TotalGrow);
            }
        }
        Free = 0;
    }
    else if (Free < 0 && Overflow == EFlexOverflow::Shrink)
    {
        float TotalShrink = 0;
        for (FlexItem const& I : Items)
        {
            TotalShrink += I.Basis * I.Shrink;
        }
        if (TotalShrink > 0)
        {
            const float Shortfall = -Free;
            for (FlexItem& I : Items)
            {
                if (I.Shrink > 0)
                {
                    const float Reduction = Shortfall * (I.Basis * I.Shrink / TotalShrink);
                    I.Basis = std::max(0.0f, I.Basis - Reduction);
                }
            }
        }
        Free = 0;
    }

    // 主轴对齐: 起始偏移与相邻间距.
    float MainCursor = 0;
    float ItemSpacing = Spacing;
    switch (MainAxisAlignment)
    {
    case EMainAxisAlignment::Start:
        MainCursor = 0;
        break;
    case EMainAxisAlignment::Center:
        MainCursor = std::max(0.0f, Free) * 0.5f;
        break;
    case EMainAxisAlignment::End:
        MainCursor = std::max(0.0f, Free);
        break;
    case EMainAxisAlignment::SpaceBetween:
        if (N > 1)
        {
            ItemSpacing += std::max(0.0f, Free) / static_cast<float>(N - 1);
        }
        break;
    case EMainAxisAlignment::SpaceAround:
        if (Free > 0)
        {
            const float Gap = Free / static_cast<float>(N);
            MainCursor = Gap * 0.5f;
            ItemSpacing += Gap;
        }
        break;
    case EMainAxisAlignment::SpaceEvenly:
        {
            const float Gap = std::max(0.0f, Free) / static_cast<float>(N + 1);
            MainCursor = Gap;
            ItemSpacing += Gap;
        }
        break;
    }

    for (FlexItem& I : Items)
    {
        float CrossSize;
        if (I.Align == ECrossAxisAlignment::Stretch)
        {
            CrossSize = std::max(0.0f, CrossTotal - I.CrossMargin);
        }
        else
        {
            CrossSize = std::min(I.CrossNatural, std::max(0.0f, CrossTotal - I.CrossMargin));
        }

        const float CrossExtent = CrossSize + I.CrossMargin;
        float CrossPos = 0;
        switch (I.Align)
        {
        case ECrossAxisAlignment::Start:
            CrossPos = CrossOrigin + I.CrossLeadMargin;
            break;
        case ECrossAxisAlignment::Center:
            CrossPos = CrossOrigin + (CrossTotal - CrossExtent) * 0.5f + I.CrossLeadMargin;
            break;
        case ECrossAxisAlignment::End:
            CrossPos = CrossOrigin + CrossTotal - CrossExtent + I.CrossLeadMargin;
            break;
        case ECrossAxisAlignment::Stretch:
            CrossPos = CrossOrigin + I.CrossLeadMargin;
            break;
        }

        const float MainSize = std::max(0.0f, I.Basis);
        const float LocalMain = MainCursor + I.MainLeadMargin;
        const float MainPos = Reverse ? MainOrigin + MainTotal - (LocalMain + MainSize)
                                      : MainOrigin + LocalMain;

        Rect Rect_;
        if (Horizontal)
        {
            Rect_ = Rect{MainPos, CrossPos, MainSize, CrossSize};
        }
        else
        {
            Rect_ = Rect{CrossPos, MainPos, CrossSize, MainSize};
        }

        I.Child->Arrange(Rect_);

        MainCursor += MainSize + I.MainMargin + ItemSpacing;
    }
}

} // namespace caelum::ui
