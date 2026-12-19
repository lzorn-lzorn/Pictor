// FlexLayoutTests.cpp — Flex 子集算法(§3.2b): 测量/排布/grow/shrink/对齐/反向/折叠.

#include "TestUi.hpp"

#include <cmath>

namespace caelum::test {

namespace {

constexpr float Eps = 1e-3f;

bool Near(float L, float R)
{
    return std::fabs(L - R) <= Eps;
}

} // namespace

CAELUM_TEST(FlexmeasureNatural)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 20};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {50, 40};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setSpacing(10);
    attach(*Root, std::move(Box));
    Root->frame();

    // 主轴 = Σ basis + spacing; 交叉轴 = max.
    const Vec2f Natural = Ref.measure(MeasureConstraints{});
    CAELUM_CHECK(Near(Natural.x(), 90) && Near(Natural.y(), 40));
}

CAELUM_TEST(FlexGrowDistributesFreeSpace)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {30, 0};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.childSlot(0).setFlexGrow(1);
    Ref.childSlot(1).setFlexGrow(3);
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Start);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    // 自由空间 40 → 按权重 1:3 → +10 / +30(30+10=40, 30+30=60).
    CAELUM_CHECK(Near(Ref.child(0).bounds().W, 40));
    CAELUM_CHECK(Near(Ref.child(1).bounds().W, 60));
    CAELUM_CHECK(Near(Ref.child(1).bounds().X, 40));
}

CAELUM_TEST(FlexShrinkOverflow)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {60, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {60, 0};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setOverflow(EFlexOverflow::Shrink);
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Start);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    // 超出 20 → shrink 权重 1:1 → 各 -10.
    CAELUM_CHECK(Near(Ref.child(0).bounds().W, 50));
    CAELUM_CHECK(Near(Ref.child(1).bounds().W, 50));
}

CAELUM_TEST(FlexSpaceBetween)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {20, 0};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setMainAxisAlignment(EMainAxisAlignment::SpaceBetween);
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Start);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    CAELUM_CHECK(Near(Ref.child(0).bounds().X, 0));
    CAELUM_CHECK(Near(Ref.child(1).bounds().X, 80));
}

CAELUM_TEST(FlexSpaceEvenly)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {20, 0};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setMainAxisAlignment(EMainAxisAlignment::SpaceEvenly);
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Start);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    // 间隙 = (100-40)/3 = 20 → 位置 20 / 60.
    CAELUM_CHECK(Near(Ref.child(0).bounds().X, 20));
    CAELUM_CHECK(Near(Ref.child(1).bounds().X, 60));
}

CAELUM_TEST(FlexRowReverse)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    Ref.setDirection(EFlexDirection::RowReverse);
    auto A = std::make_unique<SolidBox>();
    A->Desired = {20, 0};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {30, 0};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Start);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    // 主轴反转: A(20) 在右端.
    CAELUM_CHECK(Near(Ref.child(0).bounds().X, 80));
    CAELUM_CHECK(Near(Ref.child(1).bounds().X, 50));
}

CAELUM_TEST(FlexAlignSelfCenter)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<VerticalBox>();
    VerticalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {40, 20};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {40, 20};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    Ref.setCrossAxisAlignment(ECrossAxisAlignment::Stretch);
    Ref.childSlot(1).setAlignSelf(ECrossAxisAlignment::Center);
    attach(*Root, std::move(Box));
    Root->frame();
    Ref.arrange({0, 0, 100, 100});

    // A 拉伸到 100 宽; B 居中保持 40 宽.
    CAELUM_CHECK(Near(Ref.child(0).bounds().W, 100));
    CAELUM_CHECK(Near(Ref.child(1).bounds().W, 40));
    CAELUM_CHECK(Near(Ref.child(1).bounds().X, 30));
}

CAELUM_TEST(FlexCollapsedExcluded)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<HorizontalBox>();
    HorizontalBox& Ref = *Box;
    auto A = std::make_unique<SolidBox>();
    A->Desired = {30, 10};
    auto B = std::make_unique<SolidBox>();
    B->Desired = {50, 10};
    Ref.addChild(std::move(A));
    Ref.addChild(std::move(B));
    attach(*Root, std::move(Box));
    Root->frame();
    CAELUM_CHECK(Near(Ref.measure(MeasureConstraints{}).x(), 80));

    Ref.child(1).setVisibility(EVisibility::Collapsed);
    Root->frame();
    CAELUM_CHECK(Near(Ref.measure(MeasureConstraints{}).x(), 30));
}

} // namespace caelum::test
