// RegressionTests.cpp — 评审修复回归(§评审 P0/P1/P2/P3 的转正).
//
// P0-1 点击回调销毁自身 → 延迟销毁 / P1-2 屏障回调 Pop / P1-3 Tab 与文本
// 处理器 / P2-4 命中缓存 / P2-7 FindById 深层嵌套 / P2-8 Delegate 重入订阅
// 与 Subscription 悬垂 / P2-9 局部重绘 / P3 状态位回调序、SetPivot 失效、
// 悬停事件透传.

#include "TestUi.hpp"

#include <caelum/Delegate.hpp>

#include <cstdint>

namespace caelum::test {

using caelum::Delegate;
using caelum::DelegateHandle;
using caelum::Subscription;

namespace {

// 析构计数按钮(P0-1: 验证点击回调中销毁自身 → 事件末尾真正析构).
struct DtorCount
{
    static inline int Count = 0;
};

class SelfDestructButton : public Button
{
public:
    ~SelfDestructButton() override { ++DtorCount::Count; }
};

// 计数绘制盒(P2-9: 验证干净子树跳过 OnPaint).
class CountingPaintBox : public SolidBox
{
public:
    mutable int PaintCalls{0};

protected:
    void OnPaint(PaintContext& Context) const override
    {
        ++PaintCalls;
        SolidBox::OnPaint(Context);
    }
};

// 文本输入假件(P1-3: 选择性吃 Tab).
class EatTabInput : public LeafWidget
{
public:
    EatTabInput()
    {
        SetAcceptEvents(true);
        SetFocusable(true);
        Handler.Owner = this;
    }

    bool EatTab{true};
    bool GotTabInKey{false};

    struct H : ITextInputHandler
    {
        EatTabInput* Owner{nullptr};
        void HandleTextEvent(UiTextEvent const&) override {}
        bool WantsKeyForText(UiKeyEvent const& E) const override
        {
            return Owner && Owner->EatTab && E.Key == EKey::Tab;
        }
    } Handler;

    ITextInputHandler* AsTextInputHandler() noexcept override { return &Handler; }
    EventReply OnKeyDown(UiKeyEvent const& E) override
    {
        if (E.Key == EKey::Tab)
        {
            GotTabInKey = true;
        }
        return EventReplyUnhandled;
    }
};

// 焦点回调探针(P3: OnFocusGained 内查询 IsFocused 得新值).
class FocusProbe : public LeafWidget
{
public:
    FocusProbe()
    {
        SetAcceptEvents(true);
        SetFocusable(true);
    }
    bool SawFocused{false};

protected:
    void OnFocusGained() override { SawFocused = IsFocused(); }
};

// 悬停序列探针(P3: Enter 合成事件透传 Sequence).
class HoverSeqProbe : public SolidBox
{
public:
    std::uint64_t EnterSeq{0};
    bool GotEnter{false};

protected:
    EventReply OnPointerEnter(UiPointerEvent const& E, Point) override
    {
        GotEnter = true;
        EnterSeq = E.Sequence;
        return EventReplyUnhandled;
    }
};

// 深层嵌套容器(P2-7: Content → Content 链).
class DeepContent : public ContentWidget
{
};

} // namespace

CAELUM_TEST(P0ClickDestroysSelfIsDeferred)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    Panel->SetBounds({0, 0, 800, 600});
    auto Btn = std::make_unique<SelfDestructButton>();
    Btn->SetBounds({100, 50, 80, 40});
    int Clicks = 0;
    DtorCount::Count = 0;
    Btn->OnClick().Subscribe([&]() { ++Clicks; PanelRef.TakeChild(0); });
    PanelRef.AddChildToCanvas(std::move(Btn));
    Root->AddChildToCanvas(std::move(Panel));
    Root->Frame();

    Root->ProcessPointerEvent(Down(140, 70));
    CAELUM_CHECK_EQ(Clicks, 0);
    Root->ProcessPointerEvent(Up(140, 70));
    CAELUM_CHECK_EQ(Clicks, 1);                    // 点击已触发
    CAELUM_CHECK_EQ(DtorCount::Count, 1);          // 事件末尾真正析构(延迟销毁)
    CAELUM_CHECK_EQ(PanelRef.GetChildCount(), 0u);
    Root->Frame();                                 // 继续运行安全
}

CAELUM_TEST(P1BarrierCallbackPopsModal)
{
    auto Root = MakeRoot();
    auto Modal = std::make_unique<CanvasPanel>();
    CanvasPanel* ModalPtr = Modal.get();
    Modal->SetBounds({100, 100, 200, 150});
    Root->AddChildToCanvas(std::move(Modal));

    int Barriers = 0;
    Delegate<void()> Barrier;
    Barrier.Subscribe([&]() { ++Barriers; Root->GetModals().Pop(); });
    Root->GetModals().Push(ModalPtr, EModalDismiss::OnBarrierClick, std::move(Barrier));

    Root->ProcessPointerEvent(Down(500, 500));     // 模态子树外 → 屏障(回调内 Pop)
    CAELUM_CHECK_EQ(Barriers, 1);
    CAELUM_CHECK(Root->GetModals().Top() == nullptr);
}

CAELUM_TEST(P1TabGoesToTextHandlerFirst)
{
    auto Root = MakeRoot();
    auto Edit = std::make_unique<EatTabInput>();
    EatTabInput* EditPtr = Edit.get();
    Edit->SetBounds({50, 50, 200, 30});
    Root->AddChildToCanvas(std::move(Edit));
    Root->Frame();
    Root->GetFocus().RequestFocus(EditPtr);

    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(EditPtr->GotTabInKey);            // 处理器先声明吃掉 Tab
}

CAELUM_TEST(P1TabNavigatesWhenHandlerDeclines)
{
    auto Root = MakeRoot();
    auto Edit = std::make_unique<EatTabInput>();
    Edit->EatTab = false;
    EatTabInput* EditPtr = Edit.get();
    Edit->SetBounds({0, 0, 200, 30});
    Root->AddChildToCanvas(std::move(Edit));
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 40};
    Box->SetFocusable(true);
    SolidBox& BoxRef = *Box;
    Attach(*Root, std::move(Box));
    Root->Frame();
    Root->GetFocus().RequestFocus(EditPtr);

    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK_FALSE(EditPtr->GotTabInKey);
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &BoxRef);   // 焦点导航生效
}

CAELUM_TEST(P2HitCacheHitsForOffsetWidgets)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {80, 40};
    SolidBox& Ref = *Box;
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Box));
    Ref.SetBounds({100, 50, 80, 40});
    Root->Frame();

    Root->ProcessPointerEvent(Move(140, 70));
    CAELUM_CHECK_EQ(Root->GetDispatcher().GetFullHitTestCount(), 1u);
    Root->ProcessPointerEvent(Move(141, 71));                  // 同控件内移动 → 缓存命中
    CAELUM_CHECK_EQ(Root->GetDispatcher().GetFullHitTestCount(), 1u);
    Root->ProcessPointerEvent(Move(300, 300));                 // 移出 → 缓存失效全树遍历
    CAELUM_CHECK_EQ(Root->GetDispatcher().GetFullHitTestCount(), 2u);
}

CAELUM_TEST(P2PartialRepaintSkipsCleanSibling)
{
    auto Root = MakeRoot();
    auto A = std::make_unique<SolidBox>();
    A->Desired = {50, 50};
    A->Tint = {1, 0, 0, 1};
    SolidBox& ARef = *A;
    Attach(*Root, std::move(A));
    auto B = std::make_unique<CountingPaintBox>();
    B->Desired = {50, 50};
    CountingPaintBox& BRef = *B;
    Attach(*Root, std::move(B));
    Root->Frame();
    CAELUM_CHECK_EQ(BRef.PaintCalls, 1);

    ARef.SetOpacity(0.5f);                     // 只脏 A
    Root->Frame();
    CAELUM_CHECK_EQ(BRef.PaintCalls, 1);       // B 干净 → 缓存重发射, 不重绘
    CAELUM_CHECK_FALSE(Root->GetDrawList().Batches.empty());
    Root->GetDrawList().Validate();
}

CAELUM_TEST(P2PartialRepaintReemitsWithAncestorTransform)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    Panel->SetBounds({0, 0, 200, 200});
    auto Box = std::make_unique<CountingPaintBox>();
    Box->Desired = {20, 10};
    CountingPaintBox& BoxRef = *Box;
    AddAuto(PanelRef, std::move(Box));
    Attach(*Root, std::move(Panel));
    Root->Frame();
    const int Paints = BoxRef.PaintCalls;

    // 移动面板(祖先变换变化): 子级缓存不应失效, 且顶点按新变换重发射.
    CanvasSlot& Slot = static_cast<CanvasSlot&>(*Root->GetSlotForChild(PanelRef));
    Slot.SetPosition({100, 0});
    Root->Frame();
    CAELUM_CHECK_EQ(BoxRef.PaintCalls, Paints);            // 未重绘
    float MaxX = 0;
    for (auto const& V : Root->GetDrawList().Vertices)
    {
        MaxX = MaxX > V.Position.X ? MaxX : V.Position.X;
    }
    CAELUM_CHECK(MaxX >= 120 - 1e-3f);                     // 顶点已按新位置发射
}

CAELUM_TEST(P2FindByIdNestedContent)
{
    auto Root = MakeRoot();
    auto Outer = std::make_unique<DeepContent>();
    DeepContent& OuterRef = *Outer;
    auto Inner = std::make_unique<DeepContent>();
    auto Box = std::make_unique<SolidBox>();
    Box->SetId(Intern("deep-box"));
    SolidBox& BoxRef = *Box;
    Inner->SetChild(std::move(Box));
    OuterRef.SetChild(std::move(Inner));
    Attach(*Root, std::move(Outer));
    CAELUM_CHECK(Root->FindById(Intern("deep-box")) == &BoxRef);
}

CAELUM_TEST(P2DelegateReentrantSubscribeSafe)
{
    Delegate<void()> D;
    int First = 0, Second = 0;
    D.Subscribe([&]() {
        ++First;
        D.Subscribe([&]() { ++Second; });   // 广播期间订阅 → 待发队列
    });
    D();
    CAELUM_CHECK_EQ(First, 1);
    CAELUM_CHECK_EQ(Second, 0);   // 本轮不派发新订阅
    D();
    CAELUM_CHECK_EQ(First, 2);
    CAELUM_CHECK_EQ(Second, 1);   // 上一轮订阅已生效
}

CAELUM_TEST(P2SubscriptionOutlivesOwner)
{
    Subscription<void()> S;
    {
        Delegate<void()> D;
        S = Subscription<void()>(D, D.Subscribe([]() {}));
    }
    S.Reset();   // owner 已析构: 存活标志过期, 不再触碰 → 无崩溃
    CAELUM_CHECK_FALSE(S.Valid());
}

CAELUM_TEST(P3FocusStateVisibleInCallback)
{
    auto Root = MakeRoot();
    auto Probe = std::make_unique<FocusProbe>();
    FocusProbe& Ref = *Probe;
    Attach(*Root, std::move(Probe));
    Root->Frame();
    Root->GetFocus().RequestFocus(&Ref);
    CAELUM_CHECK(Ref.SawFocused);   // OnFocusGained 内 IsFocused() == true
}

CAELUM_TEST(P3SetPivotInvalidates)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {50, 30};
    SolidBox& Ref = *Box;
    Attach(*Root, std::move(Box));
    Root->Frame();
    CAELUM_CHECK_FALSE(Root->IsInvalidated(EInvalidationReason::Paint));

    Ref.SetPivot({0.5f, 0.5f});
    CAELUM_CHECK(Root->IsInvalidated(EInvalidationReason::Paint));
    CAELUM_CHECK(Root->Frame());
}

CAELUM_TEST(P3HoverEventCarriesSequence)
{
    auto Root = MakeRoot();
    auto Probe = std::make_unique<HoverSeqProbe>();
    HoverSeqProbe& Ref = *Probe;
    Probe->Desired = {50, 30};
    Attach(*Root, std::move(Probe));
    Root->Frame();

    UiPointerEvent E = Move(10, 10);
    E.Sequence = 42;
    Root->ProcessPointerEvent(E);
    CAELUM_CHECK(Ref.GotEnter);
    CAELUM_CHECK_EQ(Ref.EnterSeq, 42u);   // 悬停合成事件透传 Sequence(§5.8)
}

} // namespace caelum::test
