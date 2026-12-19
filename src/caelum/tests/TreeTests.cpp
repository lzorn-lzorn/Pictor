// TreeTests.cpp — 控件树/插槽所有权/Z 序/命中(§2.1/§4.4).

#include "TestUi.hpp"

#include <stdexcept>

namespace caelum::test {

CAELUM_TEST(AttachDetachLinkage)
{
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    SolidBox* BoxPtr = Box.get();

    PanelRef.AddChild(std::move(Box));
    CAELUM_CHECK(BoxPtr->GetParent() == &PanelRef);
    CAELUM_CHECK(BoxPtr->GetSlot() != nullptr);
    CAELUM_CHECK(PanelRef.GetSlotForChild(*BoxPtr) != nullptr);

    auto Taken = PanelRef.TakeChild(0);
    CAELUM_CHECK(Taken.get() == BoxPtr);
    CAELUM_CHECK(BoxPtr->GetParent() == nullptr);
    CAELUM_CHECK(BoxPtr->GetSlot() == nullptr);
}

CAELUM_TEST(AttachRejectsNull)
{
    auto Panel = std::make_unique<CanvasPanel>();
    bool Threw = false;
    try
    {
        Panel->AddChild(nullptr);
    }
    catch (std::invalid_argument const&)
    {
        Threw = true;
    }
    CAELUM_CHECK(Threw);
    CAELUM_CHECK_EQ(Panel->GetChildCount(), 0u);
}

// 注: "已挂接控件二次挂接"的拒绝路径(ValidateAttach)无法以非拥有 unique_ptr
// 异常安全地测试 —— 异常展开会删除参数句柄(所有权语义)。其行为由
// ValidateAttach 实现与 Slot 构造断言覆盖。
CAELUM_TEST(AttachRejectsCycle)
{
    auto Panel = std::make_unique<CanvasPanel>();
    Widget* Raw = Panel.release();   // 测试放弃所有权: 异常展开由参数句柄销毁, 无双重释放
    bool Threw = false;
    try
    {
        // 把面板挂进自身 → 环检测拒绝(§2.1 所有权不变式).
        static_cast<CanvasPanel*>(Raw)->AddChild(std::unique_ptr<Widget>(Raw));
    }
    catch (std::invalid_argument const&)
    {
        Threw = true;
    }
    CAELUM_CHECK(Threw);
}

CAELUM_TEST(ZOrderHitPriority)
{
    auto Root = MakeRoot();
    auto BoxA = std::make_unique<SolidBox>();
    BoxA->Desired = {100, 100};
    SolidBox& RefA = *BoxA;
    Attach(*Root, std::move(BoxA));
    auto BoxB = std::make_unique<SolidBox>();
    BoxB->Desired = {100, 100};
    SolidBox& RefB = *BoxB;
    Attach(*Root, std::move(BoxB));
    Root->Frame();

    // 同 Z: 后添加者在上 → B 命中.
    CAELUM_CHECK(Root->HitTest({50, 50}) == &RefB);

    // A 的 Z 更大 → A 在上(§4.4: 命中与绘制共用同一 Z 序索引).
    static_cast<CanvasSlot&>(*Root->GetSlotForChild(RefA)).SetZOrder(10);
    Root->Frame();
    CAELUM_CHECK(Root->HitTest({50, 50}) == &RefA);
}

CAELUM_TEST(HiddenNotHit)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 100};
    SolidBox& Ref = *Box;
    Attach(*Root, std::move(Box));
    Root->Frame();
    CAELUM_CHECK(Root->HitTest({50, 50}) == &Ref);

    Ref.SetVisibility(EVisibility::Hidden);
    Root->Frame();
    CAELUM_CHECK(Root->HitTest({50, 50}) == nullptr);   // B5: 隐藏控件不命中
}

CAELUM_TEST(AcceptEventsPassThrough)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();   // 默认不接受事件 → 穿透
    Panel->SetBounds({0, 0, 200, 200});
    CanvasPanel& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 100};
    SolidBox& BoxRef = *Box;
    AddAuto(PanelRef, std::move(Box));
    Attach(*Root, std::move(Panel));
    Root->Frame();

    // 面板穿透 → 子控件命中.
    CAELUM_CHECK(Root->HitTest({50, 50}) == &BoxRef);
}

CAELUM_TEST(FindById)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->SetId(Intern("health-bar"));
    PanelRef.AddChild(std::move(Box));
    Attach(*Root, std::move(Panel));

    CAELUM_CHECK(Root->FindById(Intern("health-bar")) != nullptr);
    CAELUM_CHECK(Root->FindById(Intern("missing")) == nullptr);
}

CAELUM_TEST(PendingAnchorMigratesToSlot)
{
    // 挂接前设置的锚点布局在挂接时迁移到插槽(参考语义).
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {50, 30};
    Layout L;
    L.SetPreset(LayoutPreset::BottomRight);
    L.Size = {50, 30};
    Box->SetLayout(L);   // 未挂接 → 暂存
    CAELUM_CHECK(Box->HasLayout());

    SolidBox& Ref = *Box;
    Attach(*Root, std::move(Box));
    Root->Frame();

    CAELUM_CHECK(Ref.HasLayout());
    const Rect B = Ref.GetBounds();
    CAELUM_CHECK(B.X == 800 - 50 && B.Y == 600 - 30);   // 右下角
}

} // namespace caelum::test
