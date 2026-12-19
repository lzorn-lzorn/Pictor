// RegressionTests.cpp — 评审修复回归(§评审 P0/P1/P2/P3 的转正).
//
// P0-1 点击回调销毁自身 → 延迟销毁 / P1-2 屏障回调 Pop / P1-3 Tab 与文本
// 处理器 / P2-4 命中缓存 / P2-7 findById 深层嵌套 / P2-8 Delegate 重入订阅
// 与 Subscription 悬垂 / P2-9 局部重绘 / P3 状态位回调序、setPivot 失效、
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

// 计数绘制盒(P2-9: 验证干净子树跳过 onPaint).
class CountingpaintBox : public SolidBox
{
public:
    mutable int paintCalls{0};

protected:
    void onPaint(PaintContext& Context) const override
    {
        ++paintCalls;
        SolidBox::onPaint(Context);
    }
};

// 文本输入假件(P1-3: 选择性吃 Tab).
class EatTabInput : public LeafWidget
{
public:
    EatTabInput()
    {
        setAcceptEvents(true);
        setFocusable(true);
        Handler.Owner = this;
    }

    bool EatTab{true};
    bool GotTabInKey{false};

    struct H : ITextInputHandler
    {
        EatTabInput* Owner{nullptr};
        void handleTextEvent(UiTextEvent const&) override {}
        bool wantsKeyForText(UiKeyEvent const& E) const override
        {
            return Owner && Owner->EatTab && E.Key == EKey::Tab;
        }
    } Handler;

    ITextInputHandler* asTextInputHandler() noexcept override { return &Handler; }
    EventReply onkeydown(UiKeyEvent const& E) override
    {
        if (E.Key == EKey::Tab)
        {
            GotTabInKey = true;
        }
        return EventReplyUnhandled;
    }
};

// 焦点回调探针(P3: onFocusGained 内查询 isFocused 得新值).
class FocusProbe : public LeafWidget
{
public:
    FocusProbe()
    {
        setAcceptEvents(true);
        setFocusable(true);
    }
    bool SawFocused{false};

protected:
    void onFocusGained() override { SawFocused = isFocused(); }
};

// 悬停序列探针(P3: Enter 合成事件透传 Sequence).
class HoverSeqProbe : public SolidBox
{
public:
    uint64_t EnterSeq{0};
    bool GotEnter{false};

protected:
    EventReply onPointerEnter(UiPointerEvent const& E, Point) override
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
    auto Root = makeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    Panel->setBounds({0, 0, 800, 600});
    auto Btn = std::make_unique<SelfDestructButton>();
    Btn->setBounds({100, 50, 80, 40});
    int Clicks = 0;
    DtorCount::Count = 0;
    Btn->click().subscribe([&]() { ++Clicks; PanelRef.takeChild(0); });
    PanelRef.addChildToCanvas(std::move(Btn));
    Root->addChildToCanvas(std::move(Panel));
    Root->frame();

    Root->processPointerEvent(down(140, 70));
    CAELUM_CHECK_EQ(Clicks, 0);
    Root->processPointerEvent(up(140, 70));
    CAELUM_CHECK_EQ(Clicks, 1);                    // 点击已触发
    CAELUM_CHECK_EQ(DtorCount::Count, 1);          // 事件末尾真正析构(延迟销毁)
    CAELUM_CHECK_EQ(PanelRef.childCount(), 0u);
    Root->frame();                                 // 继续运行安全
}

CAELUM_TEST(P1BarrierCallbackPopsModal)
{
    auto Root = makeRoot();
    auto Modal = std::make_unique<CanvasPanel>();
    CanvasPanel* ModalPtr = Modal.get();
    Modal->setBounds({100, 100, 200, 150});
    Root->addChildToCanvas(std::move(Modal));

    int Barriers = 0;
    Delegate<void()> Barrier;
    Barrier.subscribe([&]() { ++Barriers; Root->modals().Pop(); });
    Root->modals().Push(ModalPtr, EModalDismiss::OnBarrierClick, std::move(Barrier));

    Root->processPointerEvent(down(500, 500));     // 模态子树外 → 屏障(回调内 Pop)
    CAELUM_CHECK_EQ(Barriers, 1);
    CAELUM_CHECK(Root->modals().top() == nullptr);
}

CAELUM_TEST(P1TabGoesToTextHandlerFirst)
{
    auto Root = makeRoot();
    auto Edit = std::make_unique<EatTabInput>();
    EatTabInput* EditPtr = Edit.get();
    Edit->setBounds({50, 50, 200, 30});
    Root->addChildToCanvas(std::move(Edit));
    Root->frame();
    Root->focus().requestFocus(EditPtr);

    Root->ProcessKeyEvent(keydown(EKey::Tab));
    CAELUM_CHECK(EditPtr->GotTabInKey);            // 处理器先声明吃掉 Tab
}

CAELUM_TEST(P1TabNavigatesWhenHandlerDeclines)
{
    auto Root = makeRoot();
    auto Edit = std::make_unique<EatTabInput>();
    Edit->EatTab = false;
    EatTabInput* EditPtr = Edit.get();
    Edit->setBounds({0, 0, 200, 30});
    Root->addChildToCanvas(std::move(Edit));
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 40};
    Box->setFocusable(true);
    SolidBox& BoxRef = *Box;
    attach(*Root, std::move(Box));
    Root->frame();
    Root->focus().requestFocus(EditPtr);

    Root->ProcessKeyEvent(keydown(EKey::Tab));
    CAELUM_CHECK_FALSE(EditPtr->GotTabInKey);
    CAELUM_CHECK(Root->focus().focused() == &BoxRef);   // 焦点导航生效
}

CAELUM_TEST(P2HitCacheHitsForOffsetWidgets)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {80, 40};
    SolidBox& Ref = *Box;
    static_cast<CanvasPanel&>(*Root).addChildToCanvas(std::move(Box));
    Ref.setBounds({100, 50, 80, 40});
    Root->frame();

    Root->processPointerEvent(move(140, 70));
    CAELUM_CHECK_EQ(Root->dispatcher().fullHitTestCount(), 1u);
    Root->processPointerEvent(move(141, 71));                  // 同控件内移动 → 缓存命中
    CAELUM_CHECK_EQ(Root->dispatcher().fullHitTestCount(), 1u);
    Root->processPointerEvent(move(300, 300));                 // 移出 → 缓存失效全树遍历
    CAELUM_CHECK_EQ(Root->dispatcher().fullHitTestCount(), 2u);
}

CAELUM_TEST(P2PartialRepaintSkipsCleanSibling)
{
    auto Root = makeRoot();
    auto A = std::make_unique<SolidBox>();
    A->Desired = {50, 50};
    A->Tint = {1, 0, 0, 1};
    SolidBox& ARef = *A;
    attach(*Root, std::move(A));
    auto B = std::make_unique<CountingpaintBox>();
    B->Desired = {50, 50};
    CountingpaintBox& BRef = *B;
    attach(*Root, std::move(B));
    Root->frame();
    CAELUM_CHECK_EQ(BRef.paintCalls, 1);

    ARef.setOpacity(0.5f);                     // 只脏 A
    Root->frame();
    CAELUM_CHECK_EQ(BRef.paintCalls, 1);       // B 干净 → 缓存重发射, 不重绘
    CAELUM_CHECK_FALSE(Root->drawList().Batches.empty());
    Root->drawList().validate();
}

CAELUM_TEST(P2PartialRepaintReemitsWithAncestorTransform)
{
    auto Root = makeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    Panel->setBounds({0, 0, 200, 200});
    auto Box = std::make_unique<CountingpaintBox>();
    Box->Desired = {20, 10};
    CountingpaintBox& BoxRef = *Box;
    addAuto(PanelRef, std::move(Box));
    attach(*Root, std::move(Panel));
    Root->frame();
    const int paints = BoxRef.paintCalls;

    // 移动面板(祖先变换变化): 子级缓存不应失效, 且顶点按新变换重发射.
    CanvasSlot& Slot = static_cast<CanvasSlot&>(*Root->slotForChild(PanelRef));
    Slot.setPosition({100, 0});
    Root->frame();
    CAELUM_CHECK_EQ(BoxRef.paintCalls, paints);            // 未重绘
    float MaxX = 0;
    for (auto const& V : Root->drawList().Vertices)
    {
        MaxX = MaxX > V.Position.x() ? MaxX : V.Position.x();
    }
    CAELUM_CHECK(MaxX >= 120 - 1e-3f);                     // 顶点已按新位置发射
}

CAELUM_TEST(P2findByIdNestedContent)
{
    auto Root = makeRoot();
    auto Outer = std::make_unique<DeepContent>();
    DeepContent& OuterRef = *Outer;
    auto Inner = std::make_unique<DeepContent>();
    auto Box = std::make_unique<SolidBox>();
    Box->setId(intern("deep-box"));
    SolidBox& BoxRef = *Box;
    Inner->setChild(std::move(Box));
    OuterRef.setChild(std::move(Inner));
    attach(*Root, std::move(Outer));
    CAELUM_CHECK(Root->findById(intern("deep-box")) == &BoxRef);
}

CAELUM_TEST(P2DelegateReentrantsubscribeSafe)
{
    Delegate<void()> D;
    int First = 0, Second = 0;
    D.subscribe([&]() {
        ++First;
        D.subscribe([&]() { ++Second; });   // 广播期间订阅 → 待发队列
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
        S = Subscription<void()>(D, D.subscribe([]() {}));
    }
    S.reset();   // owner 已析构: 存活标志过期, 不再触碰 → 无崩溃
    CAELUM_CHECK_FALSE(S.isValid());
}

CAELUM_TEST(P3FocusStateVisibleInCallback)
{
    auto Root = makeRoot();
    auto Probe = std::make_unique<FocusProbe>();
    FocusProbe& Ref = *Probe;
    attach(*Root, std::move(Probe));
    Root->frame();
    Root->focus().requestFocus(&Ref);
    CAELUM_CHECK(Ref.SawFocused);   // onFocusGained 内 isFocused() == true
}

CAELUM_TEST(P3setPivotinvalidates)
{
    auto Root = makeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {50, 30};
    SolidBox& Ref = *Box;
    attach(*Root, std::move(Box));
    Root->frame();
    CAELUM_CHECK_FALSE(Root->isinvalidated(EInvalidationReason::Paint));

    Ref.setPivot({0.5f, 0.5f});
    CAELUM_CHECK(Root->isinvalidated(EInvalidationReason::Paint));
    CAELUM_CHECK(Root->frame());
}

CAELUM_TEST(P3HoverEventCarriesSequence)
{
    auto Root = makeRoot();
    auto Probe = std::make_unique<HoverSeqProbe>();
    HoverSeqProbe& Ref = *Probe;
    Probe->Desired = {50, 30};
    attach(*Root, std::move(Probe));
    Root->frame();

    UiPointerEvent E = move(10, 10);
    E.Sequence = 42;
    Root->processPointerEvent(E);
    CAELUM_CHECK(Ref.GotEnter);
    CAELUM_CHECK_EQ(Ref.EnterSeq, 42u);   // 悬停合成事件透传 Sequence(§5.8)
}

} // namespace caelum::test
