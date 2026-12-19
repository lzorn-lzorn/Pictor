// InvalidationTests.cpp — 失效位归一化/传播/测量缓存(§3.3/§3.1).

#include "TestUi.hpp"

namespace caelum::test {

CAELUM_TEST(NormalizeInvalidationRules)
{
    CAELUM_CHECK(HasInvalidation(NormalizeInvalidation(EInvalidationReason::IVisual),
                                 EInvalidationReason::Paint));
    CAELUM_CHECK(HasInvalidation(NormalizeInvalidation(EInvalidationReason::Visibility),
                                 EInvalidationReason::Paint | EInvalidationReason::HitTest));
    CAELUM_CHECK(HasInvalidation(NormalizeInvalidation(EInvalidationReason::ChildOrder),
                                 EInvalidationReason::Paint | EInvalidationReason::HitTest));
    CAELUM_CHECK(HasInvalidation(NormalizeInvalidation(EInvalidationReason::Clipping),
                                 EInvalidationReason::Paint));
    // HitTest 不影响顶点(与参考一致).
    CAELUM_CHECK_FALSE(HasInvalidation(EInvalidationReason::HitTest, PaintInvalidationReasons));
}

CAELUM_TEST(InvalidationPropagatesToRoot)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    SolidBox& Ref = *Box;
    Attach(*Root, std::move(Box));

    Ref.Invalidate(EInvalidationReason::Paint);
    CAELUM_CHECK(Root->IsInvalidated(EInvalidationReason::Paint));

    // 绘制路径消费失效(参考语义).
    CAELUM_CHECK(Root->Frame());
    CAELUM_CHECK_FALSE(Root->IsInvalidated(EInvalidationReason::Paint));
}

// 测量计数盒: 统计 OnMeasure 调用次数(缓存命中验证).
class CountingBox : public SolidBox
{
public:
    mutable int MeasureCalls{0};

protected:
    Vec2f OnMeasure(MeasureConstraints C) const override
    {
        ++MeasureCalls;
        return SolidBox::OnMeasure(C);
    }
};

CAELUM_TEST(MeasureCacheHits)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<FlexibleBox>();
    auto Box = std::make_unique<CountingBox>();
    Box->Desired = {50, 30};
    CountingBox& Ref = *Box;
    Panel->AddChild(std::move(Box));
    Attach(*Root, std::move(Panel));
    Root->Frame();   // 排布一次

    const int Before = Ref.MeasureCalls;
    Root->Frame();   // 无失效: 不重排
    Root->Invalidate(EInvalidationReason::Paint);   // 纯绘制失效: 不重测
    Root->Frame();
    CAELUM_CHECK_EQ(Ref.MeasureCalls, Before);

    Ref.Invalidate(EInvalidationReason::IVisual);   // 布局失效: 重测
    Root->Frame();
    CAELUM_CHECK(Ref.MeasureCalls > Before);
}

CAELUM_TEST(InvalidationDedupe)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    SolidBox& Ref = *Box;
    Attach(*Root, std::move(Box));

    Ref.Invalidate(EInvalidationReason::Paint);
    Ref.Invalidate(EInvalidationReason::Paint);   // 去重: 不重复传播
    CAELUM_CHECK(Root->IsInvalidated(EInvalidationReason::Paint));
    Root->Frame();
    CAELUM_CHECK_FALSE(Root->IsInvalidated(EInvalidationReason::Paint));
}

CAELUM_TEST(VisibilityThreeStates)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<FlexibleBox>();
    FlexibleBox& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {40, 20};
    PanelRef.AddChild(std::move(Box));
    Attach(*Root, std::move(Panel));
    Root->Frame();
    CAELUM_CHECK(PanelRef.GetChild(0).GetBounds() == Rect{0, 0, 40, 20});

    // Collapsed: 不参与布局 → 容器自然尺寸清零(§2.1).
    PanelRef.GetChild(0).SetVisibility(EVisibility::Collapsed);
    Root->Frame();
    const Vec2f Natural = PanelRef.Measure(MeasureConstraints{});
    CAELUM_CHECK(Natural == Vec2f{0, 0});

    // Hidden: 占位布局(重新参与), 但不绘制不命中.
    PanelRef.GetChild(0).SetVisibility(EVisibility::Hidden);
    Root->Frame();
    CAELUM_CHECK(PanelRef.GetChild(0).GetBounds() == Rect{0, 0, 40, 20});
    CAELUM_CHECK(PanelRef.GetChild(0).HitTest({10, 10}) == nullptr);
}

} // namespace caelum::test
