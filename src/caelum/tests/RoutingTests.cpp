// RoutingTests.cpp — 路由状态机验收(§15.4 M1 十三条的落实).
//
// 1 嵌套命中  2 Z 穿透  3 点击语义  4 捕获语义  5 冒泡 LocalPoint
// 6 悬停链顺序  7 焦点链循环  8 模态陷阱  9 文本路由  10 悬空引用
// 11 十万次移动零分配  12 同序列回放状态一致  13 窗口失焦焦点保留
// (+ 拖拽阈值判定)

#include "TestUi.hpp"

#include <cmath>
#include <tuple>

namespace caelum::test {

namespace {

constexpr float kEps = 1e-3f;

bool Near(float L, float R)
{
    return std::fabs(L - R) <= kEps;
}

// 冒泡观察面板: 记录自身收到的指针事件(子级未消费时冒泡到达).
class BubblePanel : public CanvasPanel
{
public:
    std::vector<Recorder::Entry> Log;

protected:
    EventReply OnPointerDown(UiPointerEvent const& E, Point L) override
    {
        Log.push_back({"Down", L, E.Button, E.Clicks});
        return EventReplyUnhandled;   // 不消费: 仅记录
    }
};

// 文本输入假件(无字体依赖): 记录文本事件并选择性吃 Tab.
class FakeTextInput : public LeafWidget
{
public:
    FakeTextInput()
    {
        SetAcceptEvents(true);
        SetFocusable(true);
        TextHandler.Owner = this;
    }

    std::vector<std::string> Received;
    bool EatTab{false};

    class Handler : public ITextInputHandler
    {
    public:
        FakeTextInput* Owner{nullptr};
        void HandleTextEvent(UiTextEvent const& E) override
        {
            if (Owner)
            {
                Owner->Received.emplace_back(E.Text);
            }
        }
        bool WantsKeyForText(UiKeyEvent const& E) const override
        {
            return Owner && Owner->EatTab && E.Key == EKey::Tab;
        }
    };

    ITextInputHandler* AsTextInputHandler() noexcept override { return &TextHandler; }

private:
    Handler TextHandler;
};

} // namespace

CAELUM_TEST(NestedHitTest)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {100, 50};
    SolidBox& BoxRef = *Box;
    AddAuto(PanelRef, std::move(Box));
    Attach(*Root, std::move(Panel));
    Root->Frame();

    // 深子优先命中.
    Root->ProcessPointerEvent(Down(50, 25));
    CAELUM_CHECK(Root->GetDispatcher().GetPressedSource() == &BoxRef);
    Root->ProcessPointerEvent(Up(50, 25));

    // 空白区域: 无目标 → 清焦点/无按下源.
    Root->ProcessPointerEvent(Down(500, 500));
    CAELUM_CHECK(Root->GetDispatcher().GetPressedSource() == nullptr);
    Root->ProcessPointerEvent(Up(500, 500));
}

CAELUM_TEST(ClickSemantics)
{
    auto Root = MakeRoot();
    auto Btn = std::make_unique<Button>();
    Button& Ref = *Btn;
    Ref.SetBounds({0, 0, 100, 40});
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Btn));
    Root->Frame();

    int Clicks = 0;
    Ref.OnClick().Subscribe([&]() { ++Clicks; });

    Root->ProcessPointerEvent(Down(50, 20));
    CAELUM_CHECK_EQ(Clicks, 0);   // Down 不产生 Click
    CAELUM_CHECK(Ref.IsPressed());

    Root->ProcessPointerEvent(Up(50, 20));
    CAELUM_CHECK_EQ(Clicks, 1);   // 按下释放同目标 → Clicked 恰一次
    CAELUM_CHECK_FALSE(Ref.IsPressed());

    Root->ProcessPointerEvent(Up(50, 20));   // 无按下状态的 Up 被忽略
    CAELUM_CHECK_EQ(Clicks, 1);
}

CAELUM_TEST(PointerCaptureSemantics)
{
    auto Root = MakeRoot();
    auto Btn = std::make_unique<Button>();
    Button& Ref = *Btn;
    Ref.SetBounds({0, 0, 100, 40});
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Btn));
    Root->Frame();

    int Clicks = 0;
    bool Pressed = false;
    Ref.OnClick().Subscribe([&]() { ++Clicks; });
    Ref.OnPressedChanged().Subscribe([&](bool P) { Pressed = P; });

    Root->ProcessPointerEvent(Down(50, 20));
    CAELUM_CHECK(Ref.IsPressed());

    // 拖出(移动只给捕获者, 悬停钉住).
    Root->ProcessPointerEvent(Move(500, 500));
    CAELUM_CHECK(Root->GetDispatcher().GetHoverTarget() == &Ref);
    CAELUM_CHECK(Ref.IsPressed());

    // 在目标外释放: Up 仍给捕获者(复位按压态), 但不产生 Clicked.
    Root->ProcessPointerEvent(Up(500, 500));
    CAELUM_CHECK_EQ(Clicks, 0);
    CAELUM_CHECK_FALSE(Ref.IsPressed());
    CAELUM_CHECK_FALSE(Pressed);
}

CAELUM_TEST(BubbleLocalPointCorrect)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<BubblePanel>();
    BubblePanel& PanelRef = *Panel;
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {50, 50};
    AddAuto(PanelRef, std::move(Box));
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Panel));
    Root->Frame();

    // 面板固定放置 + 旋转(渲染变换): 命中与坐标换算同源(§4.4).
    PanelRef.SetBounds({100, 100, 200, 100});
    PanelRef.SetRenderTransform({{1, 1}, 1.2f, {0, 0}, {0.5f, 0.5f}});
    Root->Frame();

    // 面板局部 (25,25) 处按下 → 面板收到的 LocalPoint 应等于该局部点.
    const Point Local{25, 25};
    const Point Window = WidgetGeometry::ComputeRenderTransform(PanelRef.GetBounds(),
                                                         PanelRef.GetRenderTransform())
                             .TransformPoint(Local);
    PanelRef.Log.clear();
    Root->ProcessPointerEvent(Down(Window.X, Window.Y));
    CAELUM_CHECK(PanelRef.Log.size() == 1);
    if (PanelRef.Log.size() == 1)
    {
        CAELUM_CHECK(Near(PanelRef.Log[0].Local.X, Local.X) &&
                     Near(PanelRef.Log[0].Local.Y, Local.Y));
    }
    Root->ProcessPointerEvent(Up(Window.X, Window.Y));
}

CAELUM_TEST(HoverChainOrder)
{
    // 嵌套记录面板: Enter 浅→深, Leave 深→浅(§5.2).
    auto Root = MakeRoot();
    auto Outer = std::make_unique<RecorderPanel>();
    RecorderPanel& OuterRef = *Outer;
    OuterRef.Name = "Outer";
    auto Inner = std::make_unique<RecorderPanel>();
    RecorderPanel& InnerRef = *Inner;
    InnerRef.Name = "Inner";
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {50, 50};

    std::vector<std::string> Shared;
    OuterRef.Shared = &Shared;
    InnerRef.Shared = &Shared;

    AddAuto(InnerRef, std::move(Box));      // Inner 自然尺寸 = 50x50
    AddAuto(OuterRef, std::move(Inner));    // Outer 自然尺寸 = 50x50
    Attach(*Root, std::move(Outer));
    Root->Frame();

    Root->ProcessPointerEvent(Move(25, 25));
    // Enter 浅→深: Outer 先于 Inner.
    CAELUM_CHECK(Shared.size() == 2);
    if (Shared.size() == 2)
    {
        CAELUM_CHECK(Shared[0] == "Outer:Enter" && Shared[1] == "Inner:Enter");
    }

    Root->ProcessPointerEvent(Move(500, 500));   // 全部离开
    // Leave 深→浅: Inner 先于 Outer.
    CAELUM_CHECK(Shared.size() == 4);
    if (Shared.size() == 4)
    {
        CAELUM_CHECK(Shared[2] == "Inner:Leave" && Shared[3] == "Outer:Leave");
    }
    CAELUM_CHECK(Root->GetDispatcher().GetHoverTarget() == nullptr);
}

CAELUM_TEST(FocusChainWraps)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    auto B1 = std::make_unique<Button>();
    Button& Ref1 = *B1;
    auto B2 = std::make_unique<Button>();
    Button& Ref2 = *B2;
    auto B3 = std::make_unique<Button>();
    Button& Ref3 = *B3;
    PanelRef.AddChild(std::move(B1));
    PanelRef.AddChild(std::move(B2));
    PanelRef.AddChild(std::move(B3));
    Attach(*Root, std::move(Panel));
    Root->Frame();

    Root->GetFocus().RequestFocus(&Ref1);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref2);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref3);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));   // 末端回绕
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref1);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab, EKeyModifier::Shift));   // 反向
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref3);

    Ref2.SetEnabled(false);   // 禁用过滤
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref1);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref3);
}

CAELUM_TEST(ModalTrap)
{
    auto Root = MakeRoot();
    auto Main = std::make_unique<CanvasPanel>();
    CanvasPanel& MainRef = *Main;
    auto MainBtn = std::make_unique<Button>();
    Button& MainBtnRef = *MainBtn;
    MainRef.AddChild(std::move(MainBtn));
    Attach(*Root, std::move(Main));
    Root->Frame();
    Root->GetFocus().RequestFocus(&MainBtnRef);

    auto Dialog = std::make_unique<CanvasPanel>();
    CanvasPanel& DialogRef = *Dialog;
    auto B1 = std::make_unique<Button>();
    Button& D1 = *B1;
    auto B2 = std::make_unique<Button>();
    Button& D2 = *B2;
    DialogRef.AddChild(std::move(B1));
    DialogRef.AddChild(std::move(B2));
    Attach(*Root, std::move(Dialog));
    Root->Frame();

    int BarrierClicks = 0;
    Delegate<void()> Barrier;
    Barrier.Subscribe([&]() { ++BarrierClicks; });
    Root->GetModals().Push(&DialogRef, EModalDismiss::OnBarrierClick, std::move(Barrier));

    // 焦点陷阱在栈顶: Tab 只在模态内循环.
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &D1);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &D2);
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &D1);   // 回绕, 不落到主按钮

    // 背景点击被屏障吞掉(命中栈顶子树之外).
    Root->ProcessPointerEvent(Down(500, 500));
    CAELUM_CHECK_EQ(BarrierClicks, 1);
    CAELUM_CHECK(Root->GetDispatcher().GetPressedSource() == nullptr);

    // pop 恢复保存的焦点.
    Root->GetModals().Pop();
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &MainBtnRef);
}

CAELUM_TEST(TextRouting)
{
    auto Root = MakeRoot();
    auto Text = std::make_unique<FakeTextInput>();
    FakeTextInput& Ref = *Text;
    Attach(*Root, std::move(Text));
    Root->Frame();
    Root->GetFocus().RequestFocus(&Ref);

    Root->ProcessTextEvent({false, "hello", 0, 0});
    CAELUM_CHECK(Ref.Received.size() == 1 && Ref.Received[0] == "hello");

    // 编辑器吃 Tab: 焦点不前进(§5.4).
    Ref.EatTab = true;
    Root->ProcessKeyEvent(KeyDown(EKey::Tab));
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref);
}

CAELUM_TEST(DanglingCaptureDetach)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    PanelRef.SetBounds({0, 0, 200, 200});
    auto Btn = std::make_unique<Button>();
    Button& Ref = *Btn;
    Ref.SetBounds({0, 0, 100, 40});
    PanelRef.AddChild(std::move(Btn));
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Panel));
    Root->Frame();

    Root->ProcessPointerEvent(Down(50, 20));
    CAELUM_CHECK(Ref.IsPressed());

    // 按下后 detach(对象存活): 后续事件不崩溃、缓存指针清空(§5.2).
    auto Taken = PanelRef.TakeChild(0);
    Root->ProcessPointerEvent(Up(50, 20));
    CAELUM_CHECK(Root->GetDispatcher().GetCaptureTarget() == nullptr);
    CAELUM_CHECK(Root->GetDispatcher().GetPressedSource() == nullptr);
    Taken.reset();   // 销毁(此时已无缓存指针指向)
}

CAELUM_TEST(DanglingCaptureDestroy)
{
    auto Root = MakeRoot();
    auto Panel = std::make_unique<CanvasPanel>();
    CanvasPanel& PanelRef = *Panel;
    PanelRef.SetBounds({0, 0, 200, 200});
    auto Btn = std::make_unique<Button>();
    Button& Ref = *Btn;
    Ref.SetBounds({0, 0, 100, 40});
    PanelRef.AddChild(std::move(Btn));
    static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Panel));
    Root->Frame();

    Root->ProcessPointerEvent(Down(50, 20));
    CAELUM_CHECK(Ref.IsPressed());

    // 按下后销毁(Slot 析构即时通知路由层清缓存, §5.2): 后续事件不崩溃.
    PanelRef.RemoveSlot(0);
    Root->ProcessPointerEvent(Up(50, 20));
    CAELUM_CHECK(Root->GetDispatcher().GetCaptureTarget() == nullptr);
    CAELUM_CHECK(Root->GetDispatcher().GetPressedSource() == nullptr);
}

CAELUM_TEST(ZeroAllocPointerMove)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<SolidBox>();
    Box->Desired = {300, 300};
    Attach(*Root, std::move(Box));
    Root->Frame();

    // 预热: 命中缓存/Z 序/悬停链全部就位.
    for (int I = 0; I < 10; ++I)
    {
        Root->ProcessPointerEvent(Move(10.0f + I, 10.0f));
    }

    AllocationGuard Guard;
    constexpr int kMoves = 100000;
    for (int I = 0; I < kMoves; ++I)
    {
        Root->ProcessPointerEvent(Move(10.0f + (I % 200) * 1.0f, 10.0f + (I % 100) * 1.0f));
    }
    CAELUM_CHECK_EQ(Guard.Count(), 0);   // §15.1 零分配硬指标
}

CAELUM_TEST(ReplayDeterminism)
{
    auto Build = [] {
        auto Root = MakeRoot();
        auto Panel = std::make_unique<CanvasPanel>();
        Panel->SetBounds({0, 0, 200, 200});
        auto B1 = std::make_unique<Button>();
        B1->SetId(Intern("b1"));
        B1->SetBounds({0, 0, 100, 40});
        auto B2 = std::make_unique<Button>();
        B2->SetId(Intern("b2"));
        B2->SetBounds({0, 100, 100, 40});
        Panel->AddChild(std::move(B1));
        Panel->AddChild(std::move(B2));
        static_cast<CanvasPanel&>(*Root).AddChildToCanvas(std::move(Panel));
        Root->Frame();
        return Root;
    };

    auto Run = [](UiRoot& Root) {
        Root.ProcessPointerEvent(Move(50, 20));
        Root.ProcessPointerEvent(Down(50, 20));
        Root.ProcessPointerEvent(Up(50, 20));
        Root.ProcessKeyEvent(KeyDown(EKey::Tab));
        Root.ProcessPointerEvent(Move(60, 30));
        Root.Frame();
    };

    auto A = Build();
    auto B = Build();
    Run(*A);
    Run(*B);

    // 状态快照逐字段相等(§5.8 回放确定性).
    auto Snapshot = [](UiRoot& Root) {
        Dispatcher const& D = Root.GetDispatcher();
        return std::make_tuple(
            D.GetHoverTarget() ? D.GetHoverTarget()->GetId().RawValue() : 0u,
            D.GetCaptureTarget() ? D.GetCaptureTarget()->GetId().RawValue() : 0u,
            D.GetPressedSource() ? D.GetPressedSource()->GetId().RawValue() : 0u,
            Root.GetFocus().GetFocused() ? Root.GetFocus().GetFocused()->GetId().RawValue() : 0u,
            Root.GetDrawList().Vertices.size(), Root.GetDrawList().Batches.size());
    };
    CAELUM_CHECK(Snapshot(*A) == Snapshot(*B));
}

CAELUM_TEST(WindowFocusKeepsFocus)
{
    auto Root = MakeRoot();
    auto Btn = std::make_unique<Button>();
    Button& Ref = *Btn;
    Attach(*Root, std::move(Btn));
    Root->Frame();
    Root->GetFocus().RequestFocus(&Ref);

    Root->NotifyWindowFocus(false);
    // 失焦: 键盘不派发(按钮不触发按压), 焦点对象保留(§5.4).
    Root->ProcessKeyEvent(KeyDown(EKey::Space));
    CAELUM_CHECK_FALSE(Ref.IsPressed());
    CAELUM_CHECK(Root->GetFocus().GetFocused() == &Ref);

    Root->NotifyWindowFocus(true);
    Root->ProcessKeyEvent(KeyDown(EKey::Space));
    CAELUM_CHECK(Ref.IsPressed());   // 得焦恢复派发
    Root->ProcessKeyEvent(KeyUp(EKey::Space));
    CAELUM_CHECK_FALSE(Ref.IsPressed());
}

CAELUM_TEST(DragThreshold)
{
    auto Root = MakeRoot();
    auto Box = std::make_unique<Recorder>(true);
    Box->Desired = {400, 400};
    Recorder& Ref = *Box;
    Attach(*Root, std::move(Box));
    Root->Frame();

    auto DragCount = [&] {
        int Count = 0;
        for (auto const& E : Ref.Log)
        {
            if (E.Kind == "DragStarted")
            {
                ++Count;
            }
        }
        return Count;
    };

    Root->ProcessPointerEvent(Down(50, 50));
    Root->ProcessPointerEvent(Move(52, 50));   // 2 DIP < 4: 不触发
    CAELUM_CHECK_EQ(DragCount(), 0);
    Root->ProcessPointerEvent(Move(60, 50));   // 10 DIP > 4: 触发一次
    CAELUM_CHECK_EQ(DragCount(), 1);
    Root->ProcessPointerEvent(Move(200, 50));   // 后续不再触发
    CAELUM_CHECK_EQ(DragCount(), 1);
    Root->ProcessPointerEvent(Up(200, 50));
}

} // namespace caelum::test
