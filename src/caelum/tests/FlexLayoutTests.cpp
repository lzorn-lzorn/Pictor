// FlexLayoutTests.cpp — Flex 子集算法(§3.2b): 测量/排布/grow/shrink/对齐/反向/折叠.

#include "TestUi.hpp"

#include <cmath>

namespace caelum::test {

namespace {

constexpr float kEps = 1e-3f;

bool Near(float L, float R)
{
    return std::fabs(L - R) <= kEps;
}

} // namespace

CAELUM_TEST(FlexMeasureNatural)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 20};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {50, 40};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetSpacing(10);
    Attach(*Root, std::move(Box));
    Root->Frame();

    // 主轴 = Σ basis + spacing; 交叉轴 = max.
    const Vec2f Natural = Ref.Measure(MeasureConstraints{});
    CAELUM_CHECK(Near(Natural.X, 90) && Near(Natural.Y, 40));
}

CAELUM_TEST(FlexGrowDistributesFreeSpace)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {30, 0};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.GetChildSlot(0).SetFlexGrow(1);
    Ref.GetChildSlot(1).SetFlexGrow(3);
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Start);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    // 自由空间 40 → 按权重 1:3 → +10 / +30(30+10=40, 30+30=60).
    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().W, 40));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().W, 60));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().X, 40));
}

CAELUM_TEST(FlexShrinkOverflow)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {60, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {60, 0};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetOverflow(EFlexOverflow::Shrink);
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Start);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    // 超出 20 → shrink 权重 1:1 → 各 -10.
    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().W, 50));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().W, 50));
}

CAELUM_TEST(FlexSpaceBetween)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {20, 0};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetMainAxisAlignment(EMainAxisAlignment::SpaceBetween);
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Start);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().X, 0));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().X, 80));
}

CAELUM_TEST(FlexSpaceEvenly)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {20, 0};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetMainAxisAlignment(EMainAxisAlignment::SpaceEvenly);
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Start);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    // 间隙 = (100-40)/3 = 20 → 位置 20 / 60.
    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().X, 20));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().X, 60));
}

CAELUM_TEST(FlexRowReverse)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    Ref.SetDirection(EFlexDirection::RowReverse);
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {30, 0};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Start);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    // 主轴反转: A(20) 在右端.
    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().X, 80));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().X, 50));
}

CAELUM_TEST(FlexAlignSelfCenter)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<VerticalBox>();
    VerticalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {40, 20};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {40, 20};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Ref.SetCrossAxisAlignment(ECrossAxisAlignment::Stretch);
    Ref.GetChildSlot(1).SetAlignSelf(ECrossAxisAlignment::Center);
    Attach(*Root, std::move(Box));
    Root->Frame();
    Ref.Arrange({0, 0, 100, 100});

    // A 拉伸到 100 宽; B 居中保持 40 宽.
    CAELUM_CHECK(Near(Ref.GetChild(0).GetBounds().W, 100));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().W, 40));
    CAELUM_CHECK(Near(Ref.GetChild(1).GetBounds().X, 30));
}

CAELUM_TEST(FlexCollapsedExcluded)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 10};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {50, 10};
    Ref.AddChild(std::move(A));
    Ref.AddChild(std::move(B));
    Attach(*Root, std::move(Box));
    Root->Frame();
    CAELUM_CHECK(Near(Ref.Measure(MeasureConstraints{}).X, 80));

    Ref.GetChild(1).SetVisibility(EVisibility::Collapsed);
    Root->Frame();
    CAELUM_CHECK(Near(Ref.Measure(MeasureConstraints{}).X, 30));
}

} // namespace caelum::test
