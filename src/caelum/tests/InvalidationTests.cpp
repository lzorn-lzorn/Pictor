// InvalidationTests.cpp — 失效位归一化/传播/测量缓存(§3.3/§3.1).

#include "TestUi.hpp"

namespace caelum::test {

CAELUM_TEST(normalizeInvalidationRules)
{
    CAELUM_CHECK(hasInvalidation(normalizeInvalidation(EInvalidationReason::IVisual),
                                 EInvalidationReason::Paint));
    CAELUM_CHECK(hasInvalidation(normalizeInvalidation(EInvalidationReason::Visibility),
                                 EInvalidationReason::Paint | EInvalidationReason::hitTest));
    CAELUM_CHECK(hasInvalidation(normalizeInvalidation(EInvalidationReason::ChildOrder),
                                 EInvalidationReason::Paint | EInvalidationReason::hitTest));
    CAELUM_CHECK(hasInvalidation(normalizeInvalidation(EInvalidationReason::Clipping),
                                 EInvalidationReason::Paint));
    // hitTest 不影响顶点(与参考一致).
    CAELUM_CHECK_FALSE(hasInvalidation(EInvalidationReason::hitTest, PaintInvalidationReasons));
}

CAELUM_TEST(InvalidationPropagatesToRoot)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<SolidBox>();
    SolidBox& Ref = *Box;
    attach(*Root, std::move(Box));

    Ref.invalidate(EInvalidationReason::Paint);
    CAELUM_CHECK(Root->isinvalidated(EInvalidationReason::Paint));

    // 绘制路径消费失效(参考语义).
    CAELUM_CHECK(Root->frame());
    CAELUM_CHECK_FALSE(Root->isinvalidated(EInvalidationReason::Paint));
}

// 测量计数盒: 统计 onMeasure 调用次数(缓存命中验证).
class CountingBox : public SolidBox
{
public:
    mutable int measureCalls{0};

protected:
    Vec2f onMeasure(MeasureConstraints C) const override
    {
        ++measureCalls;
        return SolidBox::onMeasure(C);
    }
};

CAELUM_TEST(measureCacheHits)
{
    auto Root = makeRoot();
    auto Panel = std::make_unique<FlexibleBox>();
    auto Box = std::make_unique<CountingBox>();
    Box->Desired = {50, 30};
    CountingBox& Ref = *Box;
    Panel->addChild(std::move(Box));
    attach(*Root, std::move(Panel));
    Root->frame();   // 排布一次

    const int Before = Ref.measureCalls;
    Root->frame();   // 无失效: 不重排
    Root->invalidate(EInvalidationReason::Paint);   // 纯绘制失效: 不重测
    Root->frame();
    CAELUM_CHECK_EQ(Ref.measureCalls, Before);

    Ref.invalidate(EInvalidationReason::IVisual);   // 布局失效: 重测
    Root->frame();
    CAELUM_CHECK(Ref.measureCalls > Before);
}

CAELUM_TEST(InvalidationDedupe)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<SolidBox>();
    SolidBox& Ref = *Box;
    attach(*Root, std::move(Box));

    Ref.invalidate(EInvalidationReason::Paint);
    Ref.invalidate(EInvalidationReason::Paint);   // 去重: 不重复传播
    CAELUM_CHECK(Root->isinvalidated(EInvalidationReason::Paint));
    Root->frame();
    CAELUM_CHECK_FALSE(Root->isinvalidated(EInvalidationReason::Paint));
}

CAELUM_TEST(VisibilityThreeStates)
{
    auto Root = makeRoot();
    auto Panel = std::make_unique<FlexibleBox>();
    FlexibleBox& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {40, 20};
    PanelRef.addChild(std::move(Box));
    attach(*Root, std::move(Panel));
    Root->frame();
    CAELUM_CHECK(PanelRef.child(0).bounds() == Rect{0, 0, 40, 20});

    // Collapsed: 不参与布局 → 容器自然尺寸清零(§2.1).
    PanelRef.child(0).setVisibility(EVisibility::Collapsed);
    Root->frame();
    const Vec2f Natural = PanelRef.measure(MeasureConstraints{});
    CAELUM_CHECK(Natural == Vec2f{0, 0});

    // Hidden: 占位布局(重新参与), 但不绘制不命中.
    PanelRef.child(0).setVisibility(EVisibility::Hidden);
    Root->frame();
    CAELUM_CHECK(PanelRef.child(0).bounds() == Rect{0, 0, 40, 20});
    CAELUM_CHECK(PanelRef.child(0).hitTest({10, 10}) == nullptr);
}

} // namespace caelum::test
