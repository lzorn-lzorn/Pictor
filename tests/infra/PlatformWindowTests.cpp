// PlatformWindowTests.cpp — 窗口基础能力测试(infra 平台层; Mock 后端
// headless, 无 SDL/渲染依赖).
//
// 覆盖(窗口能力下放后的底层契约):
//   * 创建期属性 → 运行时 setter → attributes() 快照往返;
//   * 策略执行: minimizable/maximizable/closable(false 时拒绝命令);
//   * moveable + 交互式拖动(begin/update/end);
//   * 子窗口布局: None/owned-default-position/Flex/Tiling 与关系列表、
//     级联销毁;
//   * 窗口级事件回调(Focus/Moved/Hidden/Closed/Destroyed);
//   * active=false 命中测试过滤; modal/置顶层级推导.

#include "TestHarness.hpp"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/IGenericWindow.hpp>
#include <infra/platform/IWindowManager.hpp>
#include <infra/platform/backends/MockBackend.hpp>

#include <bitset>
#include <utility>
#include <vector>

namespace {

/// @brief 平台测试基座: GenericApplication + Mock 后端.
struct Fixture {
    infra::GenericApplication App;

    Fixture() {
        infra::AppInitDescriptor Desc;
        Desc.Backend = infra::platform::createMockBackend();
        REQUIRE(App.initialize(std::move(Desc)));
    }

    /// @brief 窗口管理器访问(注意: initialize 会重建内部 Impl, 不能缓存引用).
    infra::IWindowManager& WM() { return App.getWindowManager(); }

    /// @brief 创建窗口(默认由引擎决定位置; 显式传 Bounds 时按给定位置).
    infra::WindowRef makeWindow(infra::WindowDescriptor D = {}) {
        if (D.Bounds.Width == 0) {
            D.Bounds = infra::Rectangle{0, 0, 640, 480};
        }
        infra::WindowRef const Ref = WM().createWindow(D);
        REQUIRE(Ref != infra::InvalidWindow);
        return Ref;
    }

    /// @brief 创建父窗口并设置子窗口布局属性.
    infra::WindowRef makeParent(infra::Rectangle Bounds,
                                infra::EChildrenLayout Layout,
                                infra::Vec2i ChildOffset = {},
                                infra::Vec2i OwnedOffset = {}) {
        infra::WindowDescriptor D;
        D.Bounds = Bounds;
        D.UseDefaultPosition = false;
        D.ChildrenLayout = Layout;
        D.ChildDefaultPosition = ChildOffset;
        D.OwnedDefaultPosition = OwnedOffset;
        return makeWindow(D);
    }

    /// @brief 创建子/持有窗口(未显式给位置 → 由父窗口布局规则决定).
    infra::WindowRef makeChild(infra::WindowRef Parent,
                               infra::EWindowRelationship Relation,
                               int32_t W, int32_t H) {
        infra::WindowDescriptor D;
        D.Parent = Parent;
        D.Relationship = Relation;
        D.Bounds = infra::Rectangle{0, 0, W, H};
        D.UseDefaultPosition = true;
        return makeWindow(D);
    }
};

} // namespace

// ============================ 属性往返 =======================================

TEST_CASE(WindowAttributesRoundTrip) {
    Fixture F;
    infra::WindowDescriptor D;
    D.Bounds = infra::Rectangle{10, 20, 640, 480};
    D.Resizable = false;
    D.Minimizable = false;
    D.Maximizable = false;
    D.Closable = false;
    D.Decorated = false;
    D.Transparent = true;
    D.Focusable = false;
    D.Modal = true;
    D.Moveable = true;
    D.Active = false;
    infra::WindowRef const Ref = F.makeWindow(D);

    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);
    using WA = infra::WindowAttributes;
    auto A = Win->attributes();
    CHECK(!A.get(WA::Resizable));
    CHECK(!A.get(WA::Minimizable));
    CHECK(!A.get(WA::Maximizable));
    CHECK(!A.get(WA::Closable));
    CHECK(!A.get(WA::Decorated));
    CHECK(A.get(WA::Transparent));
    CHECK(!A.get(WA::Focusable));
    CHECK(A.get(WA::Modal));
    CHECK(A.get(WA::Moveable));
    CHECK(!A.get(WA::Active));

    // 运行时 setter → 属性反转(经 IGenericWindow 直接设置).
    Win->setResizable(true);
    Win->setMinimizable(true);
    Win->setMaximizable(true);
    Win->setClosable(true);
    Win->setDecorated(true);
    Win->setFocusable(true);
    Win->setModal(false);
    Win->setMoveable(false);
    Win->setActive(true);
    A = Win->attributes();
    CHECK(A.get(WA::Resizable));
    CHECK(A.get(WA::Minimizable));
    CHECK(A.get(WA::Maximizable));
    CHECK(A.get(WA::Closable));
    CHECK(A.get(WA::Decorated));
    CHECK(A.get(WA::Focusable));
    CHECK(!A.get(WA::Modal));
    CHECK(!A.get(WA::Moveable));
    CHECK(A.get(WA::Active));

    // 几何与标题命令.
    Win->setTitle("Insight");
    Win->setPosition(111, 222);
    Win->setSize(800, 600);
    Win->setMinimumSize(100, 100);
    Win->setMaximumSize(1024, 768);
    infra::WindowState const S = Win->stateSnapshot();
    CHECK_EQ(S.Bounds.X, 111);
    CHECK_EQ(S.Bounds.Y, 222);
    CHECK_EQ(S.Bounds.Width, 800);
    CHECK_EQ(S.Bounds.Height, 600);
}

TEST_CASE(MinimizeMaximizeClosablePolicy) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    // maximizable=false → 最大化被拒; minimizable 保持缺省 true → 允许.
    F.WM().setMaximizable(Ref, false);
    CHECK(F.WM().maximizeWindow(Ref) == false);
    CHECK(F.WM().minimizeWindow(Ref) == true);

    // minimizable=false → 最小化被拒.
    F.WM().setMinimizable(Ref, false);
    CHECK(F.WM().minimizeWindow(Ref) == false);

    // closable=false → 关闭请求被拒; 恢复后放行.
    F.WM().setClosable(Ref, false);
    CHECK(Win->requestClose() == false);
    F.WM().setClosable(Ref, true);
    CHECK(Win->requestClose() == true);
}

TEST_CASE(InteractiveMove) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();   // 缺省 {0,0,1280,720}, moveable=false
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    // moveable=false → 拖动被拒.
    CHECK(F.WM().beginInteractiveMove(Ref, 10, 10) == false);
    CHECK(F.WM().interactiveMoveWindow() == infra::InvalidWindow);

    F.WM().setMoveable(Ref, true);
    CHECK(Win->attributes().get(infra::WindowAttributes::Moveable) == true);
    CHECK(F.WM().beginInteractiveMove(Ref, 50, 60) == true);
    CHECK(F.WM().interactiveMoveWindow() == Ref);
    // 抓取点 (50,60) → 指针 (80,90): 窗口位移 (+30, +30).
    CHECK(F.WM().updateInteractiveMove(80, 90) == true);
    infra::WindowState S = F.WM().getState(Ref);
    CHECK_EQ(S.Bounds.X, 30);
    CHECK_EQ(S.Bounds.Y, 30);
    F.WM().endInteractiveMove();
    CHECK(F.WM().interactiveMoveWindow() == infra::InvalidWindow);
    CHECK(F.WM().updateInteractiveMove(0, 0) == false);
}

// ============================ 子窗口布局 =====================================

TEST_CASE(ChildLayoutNoneAndOwnedDefaultPosition) {
    Fixture F;
    infra::WindowRef const Parent = F.makeParent({100, 100, 400, 300},
                                                 infra::EChildrenLayout::None,
                                                 {10, 20}, {5, 5});
    infra::IGenericWindow *PWin = F.WM().findWindow(Parent);
    REQUIRE(PWin != nullptr);

    infra::WindowRef const Child = F.makeChild(Parent, infra::EWindowRelationship::Child, 200, 100);
    infra::WindowState S = F.WM().getState(Child);
    CHECK_EQ(S.Bounds.X, 110);   // 100 + child-default-position.x
    CHECK_EQ(S.Bounds.Y, 120);   // 100 + child-default-position.y
    CHECK_EQ(S.Bounds.Width, 200);
    CHECK_EQ(S.Bounds.Height, 100);

    infra::WindowRef const Owned = F.makeChild(Parent, infra::EWindowRelationship::Owned, 200, 100);
    S = F.WM().getState(Owned);
    CHECK_EQ(S.Bounds.X, 105);   // 100 + owned-default-position.x
    CHECK_EQ(S.Bounds.Y, 105);
    // owned 的 zorder 强制 = 宿主 + 1(不接受配置).
    CHECK_EQ(F.WM().findWindow(Owned)->zOrder(), F.WM().findWindow(Parent)->zOrder() + 1);

    // 关系列表由底层维护.
    CHECK(PWin->children().size() == 1);
    CHECK(PWin->ownedWindows().size() == 1);
    CHECK(PWin->children()[0]->ref() == Child);
    CHECK(PWin->ownedWindows()[0]->ref() == Owned);

    // 级联销毁: 父销毁 → 子/持有窗口一并失效.
    CHECK(F.WM().destroyWindow(Parent) == true);
    CHECK(F.WM().isWindowValid(Child) == false);
    CHECK(F.WM().isWindowValid(Owned) == false);
}

TEST_CASE(ChildLayoutFlex) {
    Fixture F;
    infra::WindowRef const Parent = F.makeParent({100, 100, 400, 300},
                                                 infra::EChildrenLayout::FlexHorizontalRight);
    infra::WindowRef const C1 = F.makeChild(Parent, infra::EWindowRelationship::Child, 100, 80);
    infra::WindowState S = F.WM().getState(C1);
    // 首个: 紧贴父窗口右边; size.y = 父窗口 size.y.
    CHECK_EQ(S.Bounds.X, 500);
    CHECK_EQ(S.Bounds.Y, 100);
    CHECK_EQ(S.Bounds.Width, 100);
    CHECK_EQ(S.Bounds.Height, 300);

    infra::WindowRef const C2 = F.makeChild(Parent, infra::EWindowRelationship::Child, 120, 90);
    S = F.WM().getState(C2);
    CHECK_EQ(S.Bounds.X, 600);   // 上一个子窗口右边
    CHECK_EQ(S.Bounds.Y, 100);
    CHECK_EQ(S.Bounds.Width, 120);
    CHECK_EQ(S.Bounds.Height, 300);

    // 销毁子窗口后关系列表摘除.
    F.WM().destroyWindow(C2);
    infra::IGenericWindow *PWin = F.WM().findWindow(Parent);
    REQUIRE(PWin != nullptr);
    CHECK(PWin->children().size() == 1);
    CHECK(PWin->children()[0]->ref() == C1);
}

TEST_CASE(ChildLayoutFlexVerticalBottom) {
    Fixture F;
    infra::WindowRef const Parent = F.makeParent({100, 100, 400, 300},
                                                 infra::EChildrenLayout::FlexVerticalBottom);
    infra::WindowRef const C1 = F.makeChild(Parent, infra::EWindowRelationship::Child, 100, 80);
    infra::WindowState S = F.WM().getState(C1);
    // 首个: 紧贴父窗口下边; size.x = 父窗口 size.x.
    CHECK_EQ(S.Bounds.X, 100);
    CHECK_EQ(S.Bounds.Y, 400);
    CHECK_EQ(S.Bounds.Width, 400);
    CHECK_EQ(S.Bounds.Height, 80);

    infra::WindowRef const C2 = F.makeChild(Parent, infra::EWindowRelationship::Child, 100, 90);
    S = F.WM().getState(C2);
    CHECK_EQ(S.Bounds.X, 100);
    CHECK_EQ(S.Bounds.Y, 480);
    CHECK_EQ(S.Bounds.Width, 400);
    CHECK_EQ(S.Bounds.Height, 90);
}

TEST_CASE(ChildLayoutTiling) {
    Fixture F;
    infra::WindowRef const Parent = F.makeParent({100, 100, 400, 300},
                                                 infra::EChildrenLayout::TilingHorizontalRight);
    // 第 1 个: 网格 1x1 → 单元格 = 父窗口尺寸, 紧贴右侧.
    infra::WindowRef const C1 = F.makeChild(Parent, infra::EWindowRelationship::Child, 100, 80);
    infra::WindowState S = F.WM().getState(C1);
    CHECK_EQ(S.Bounds.X, 500);
    CHECK_EQ(S.Bounds.Y, 100);
    CHECK_EQ(S.Bounds.Width, 400);
    CHECK_EQ(S.Bounds.Height, 300);

    // 第 2 个: 网格 2 行 1 列 → 单元格 400x150, 第 2 行.
    infra::WindowRef const C2 = F.makeChild(Parent, infra::EWindowRelationship::Child, 100, 80);
    S = F.WM().getState(C2);
    CHECK_EQ(S.Bounds.X, 500);
    CHECK_EQ(S.Bounds.Y, 250);
    CHECK_EQ(S.Bounds.Width, 400);
    CHECK_EQ(S.Bounds.Height, 150);
}

// ============================ 窗口级事件 =====================================

TEST_CASE(WindowEvents) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    std::vector<infra::EGenericWindowEvent> Events;
    Win->setWindowEventHandler([&](infra::WindowEventData const& Data) {
        Events.push_back(Data.Event);
    });

    // 焦点获得(Mock raise 经事件管道投递 → 窗口对象回调).
    F.WM().raiseWindow(Ref);
    // 移动 + 缩放(setBounds → Mock 投递 WindowMoved/WindowResized).
    F.WM().setBounds(Ref, infra::Rectangle{50, 60, 800, 600});
    // 隐藏.
    F.WM().hideWindow(Ref);
    // 销毁(Closed + Destroyed 同步派发).
    F.WM().destroyWindow(Ref);

    bool HasFocus = false, HasMoved = false, HasResized = false, HasHidden = false;
    bool HasClosed = false, HasDestroyed = false;
    for (infra::EGenericWindowEvent E : Events) {
        HasFocus     = HasFocus || E == infra::EGenericWindowEvent::FocusGained;
        HasMoved     = HasMoved || E == infra::EGenericWindowEvent::Moved;
        HasResized   = HasResized || E == infra::EGenericWindowEvent::Resized;
        HasHidden    = HasHidden || E == infra::EGenericWindowEvent::Hidden;
        HasClosed    = HasClosed || E == infra::EGenericWindowEvent::Closed;
        HasDestroyed = HasDestroyed || E == infra::EGenericWindowEvent::Destroyed;
    }
    CHECK(HasFocus);
    CHECK(HasMoved);
    CHECK(HasResized);
    CHECK(HasHidden);
    CHECK(HasClosed);
    CHECK(HasDestroyed);
}

// ============================ active / 层级 ==================================

TEST_CASE(ActiveHitTestFiltering) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();   // {0,0,1280,720} 缺省, 可见
    CHECK(F.WM().windowFromPoint(50, 50) == Ref);

    F.WM().setActive(Ref, false);
    CHECK(F.WM().windowFromPoint(50, 50) == infra::InvalidWindow);

    F.WM().setActive(Ref, true);
    CHECK(F.WM().windowFromPoint(50, 50) == Ref);
}

TEST_CASE(ModalLayerDerivation) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    CHECK(Win->layer() == infra::EWindowLayer::Normal);
    F.WM().setAlwaysOnTop(Ref, true);
    CHECK(Win->layer() == infra::EWindowLayer::Top);
    F.WM().setModal(Ref, true);
    CHECK(Win->layer() == infra::EWindowLayer::Modal);
    CHECK(Win->attributes().get(infra::WindowAttributes::Modal) == true);
    // 取消模态 → 回到置顶层(AlwaysOnTop 仍成立).
    F.WM().setModal(Ref, false);
    CHECK(Win->layer() == infra::EWindowLayer::Top);
    F.WM().setAlwaysOnTop(Ref, false);
    CHECK(Win->layer() == infra::EWindowLayer::Normal);
}

TEST_CASE(VisibleToggle) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    Win->setVisible(false);
    CHECK(Win->state() == infra::EGenericWindowState::Hidden);
    Win->setVisible(true);
    CHECK(Win->state() == infra::EGenericWindowState::Shown);
}

TEST_CASE(WindowAttributesBitsetBitOps) {
    using WA = infra::WindowAttributes;
    WA A;
    // 每属性 = 1 bit; set/test 即位运算.
    A.Bits.set(WA::Resizable).set(WA::Closable).set(WA::Active);
    CHECK_EQ(A.Bits.count(), 3u);
    CHECK(A.Bits.test(WA::Resizable));
    CHECK(!A.Bits.test(WA::Modal));

    // 掩码组合: 策略位(Minimizable|Maximizable|Closable)批量置位/清位.
    std::bitset<WA::BitCount> PolicyMask;
    PolicyMask.set(WA::Minimizable).set(WA::Maximizable).set(WA::Closable);
    A.Bits |= PolicyMask;                       // 位或: 批量置位
    CHECK((A.Bits & PolicyMask) == PolicyMask); // 位与: 掩码提取
    A.Bits &= ~PolicyMask;                      // 位与 + 取反: 批量清位
    CHECK_EQ((A.Bits & PolicyMask).count(), 0u);
    CHECK(A.Bits.test(WA::Resizable));          // 其余位不受掩码操作影响

    // 具名糖与位运算一致.
    A.set(WA::Modal, true);
    CHECK(A.get(WA::Modal));
    CHECK(A.Bits.test(WA::Modal));
    A.set(WA::Modal, false);
    CHECK(!A.get(WA::Modal));
}

// ============================ 数据型属性 =====================================

TEST_CASE(OpacityAspectRoundTrip) {
    Fixture F;
    infra::WindowDescriptor D;
    D.Opacity = 0.8f;
    D.MinAspect = 1.0f;
    D.MaxAspect = 2.0f;
    infra::WindowRef const Ref = F.makeWindow(D);
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    CHECK(Win->opacity() == 0.8f);
    auto [MinA, MaxA] = Win->aspectRatio();
    CHECK(MinA == 1.0f);
    CHECK(MaxA == 2.0f);

    // 运行时 setter + 钳位(0..1).
    Win->setOpacity(1.5f);
    CHECK(Win->opacity() == 1.0f);
    Win->setOpacity(-0.5f);
    CHECK(Win->opacity() == 0.0f);

    Win->setAspectRatio(1.6f, 1.6f);   // 固定 16:10
    auto [MinB, MaxB] = Win->aspectRatio();
    CHECK(MinB == 1.6f);
    CHECK(MaxB == 1.6f);
    // 非法约束(min > max)被拒绝.
    CHECK(F.WM().setAspectRatio(Ref, 2.0f, 1.0f) == false);
}

TEST_CASE(IconShapeTaskbarProgress) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    // 图标(RGBA8 2x2 = 16 字节).
    std::vector<uint8_t> Rgba(16, 0xFF);
    CHECK(F.WM().setWindowIcon(Ref, 2, 2, Rgba) == true);
    CHECK(F.WM().setWindowIcon(Ref, 2, 2, std::span<uint8_t const>{}) == false);

    // 形状遮罩(2x2 = 4 字节 alpha).
    std::vector<uint8_t> Alpha = {255, 0, 255, 0};
    CHECK(F.WM().setWindowShape(Ref, 2, 2, Alpha) == true);
    CHECK(F.WM().setWindowShape(Ref, 2, 2, std::span<uint8_t const>{}) == false);

    // 任务栏进度.
    CHECK(F.WM().setTaskbarProgress(Ref, 0.5f) == true);
    CHECK(F.WM().setTaskbarProgress(Ref, -1.0f) == true);   // 清除
}

// ============================ 抓取/面板/穿透 =================================

TEST_CASE(GrabsNoActivateClickThrough) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);
    using WA = infra::WindowAttributes;

    // 输入抓取(位集 + 后端转发).
    Win->setMouseGrab(true);
    Win->setKeyboardGrab(true);
    Win->setRelativeMouseMode(true);
    Win->setMouseRect(10, 10, 100, 100);
    Win->setMouseRect(0, 0, 0, 0);   // 解除
    auto A = Win->attributes();
    CHECK(A.get(WA::MouseGrab));
    CHECK(A.get(WA::KeyboardGrab));
    CHECK(A.get(WA::RelativeMouse));

    // 不激活面板: 激活仲裁拒绝(用户手势也不抢占).
    Win->setNoActivate(true);
    CHECK(Win->attributes().get(WA::NoActivate));
    CHECK(F.WM().requestActivation(Ref, false) == false);
    CHECK(F.WM().requestActivation(Ref, true) == false);
    Win->setNoActivate(false);
    CHECK(F.WM().requestActivation(Ref, false) == true);

    // 点击穿透: 命中测试跳过.
    Win->setClickThrough(true);
    CHECK(F.WM().windowFromPoint(50, 50) == infra::InvalidWindow);
    Win->setClickThrough(false);
    CHECK(F.WM().windowFromPoint(50, 50) == Ref);

    // 深色标题栏(属性位; Mock 后端支持).
    Win->setDarkTitlebar(true);
    CHECK(Win->attributes().get(WA::DarkTitlebar));
}

// ============================ 命中测试区域 ===================================

TEST_CASE(HitTestZonesAndToggle) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();   // {0,0,1280,720}
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    // 未设置区域 = 整个窗口普通区域.
    CHECK(F.WM().hitTestWindow(Ref, 640, 360) == infra::EWindowHitZone::Normal);

    // 显式区域: 中部拖动区 + 10px resize 边框带.
    infra::WindowHitTestArea Area;
    Area.DragAreas.push_back({600, 300, 80, 120});
    Area.ResizeBorder = 10;
    F.WM().setHitTestArea(Ref, Area);
    CHECK(Win->hitTestArea().ResizeBorder == 10);
    CHECK(F.WM().hitTestWindow(Ref, 640, 360) == infra::EWindowHitZone::Draggable);
    CHECK(F.WM().hitTestWindow(Ref, 5, 5) == infra::EWindowHitZone::ResizeTopLeft);
    CHECK(F.WM().hitTestWindow(Ref, 640, 715) == infra::EWindowHitZone::ResizeBottom);
    CHECK(F.WM().hitTestWindow(Ref, 1275, 360) == infra::EWindowHitZone::ResizeRight);
    CHECK(F.WM().hitTestWindow(Ref, 200, 200) == infra::EWindowHitZone::Normal);

    // 清空区域 → 回到全窗口 Normal.
    F.WM().setHitTestArea(Ref, {});
    CHECK(F.WM().hitTestWindow(Ref, 5, 5) == infra::EWindowHitZone::Normal);

    // HitTestable 开关.
    F.WM().setHitTestable(Ref, false);
    CHECK(F.WM().windowFromPoint(640, 360) == infra::InvalidWindow);
    F.WM().setHitTestable(Ref, true);
    CHECK(F.WM().windowFromPoint(640, 360) == Ref);
}

// ============================ 运动边界事件 ===================================

TEST_CASE(MotionBeginEndEvents) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    std::vector<infra::EGenericWindowEvent> Events;
    Win->setWindowEventHandler([&](infra::WindowEventData const& Data) {
        Events.push_back(Data.Event);
    });

    // 首次移动 → MoveBegin + Moved.
    F.WM().setBounds(Ref, infra::Rectangle{10, 0, 1280, 720});
    // 再次移动 → 仅 Moved.
    F.WM().setBounds(Ref, infra::Rectangle{20, 0, 1280, 720});
    // 缩放 → ResizeBegin + Resized.
    F.WM().setBounds(Ref, infra::Rectangle{20, 0, 1400, 800});
    // 帧末结算 → MoveEnd + ResizeEnd.
    F.WM().finalizeWindowMotion();

    size_t MoveBegin = 0, MoveEnd = 0, Moved = 0, ResizeBegin = 0, ResizeEnd = 0, Resized = 0;
    for (infra::EGenericWindowEvent E : Events) {
        MoveBegin  += E == infra::EGenericWindowEvent::MoveBegin ? 1 : 0;
        MoveEnd    += E == infra::EGenericWindowEvent::MoveEnd ? 1 : 0;
        Moved      += E == infra::EGenericWindowEvent::Moved ? 1 : 0;
        ResizeBegin += E == infra::EGenericWindowEvent::ResizeBegin ? 1 : 0;
        ResizeEnd  += E == infra::EGenericWindowEvent::ResizeEnd ? 1 : 0;
        Resized    += E == infra::EGenericWindowEvent::Resized ? 1 : 0;
    }
    CHECK_EQ(MoveBegin, 1u);
    CHECK_EQ(MoveEnd, 1u);
    CHECK_EQ(Moved, 2u);
    CHECK_EQ(ResizeBegin, 1u);
    CHECK_EQ(ResizeEnd, 1u);
    CHECK_EQ(Resized, 1u);
}

// ============================ 显示器切换 =====================================

TEST_CASE(SetMonitorMovesWindow) {
    Fixture F;
    infra::WindowRef const Ref = F.makeWindow();
    infra::IGenericWindow *Win = F.WM().findWindow(Ref);
    REQUIRE(Win != nullptr);

    // Mock 显示器初始工作区 {0,0,1920,1080}; 移动窗口到别处再切回.
    F.WM().setBounds(Ref, infra::Rectangle{50, 60, 640, 480});
    CHECK(F.WM().setMonitor(Ref, static_cast<infra::MonitorRef>(12345)) == false);   // 无效显示器被拒
    auto* Mock = static_cast<infra::platform::MockBackend*>(F.App.getBackend());
    Mock->scriptMonitorBounds(infra::Rectangle{1000, 0, 1920, 1080});
    infra::MonitorRef const Monitor = F.App.getMonitorManager().getPrimaryMonitor();
    CHECK(F.WM().setMonitor(Ref, Monitor) == true);
    infra::WindowState const S = F.WM().getState(Ref);
    CHECK_EQ(S.Bounds.X, 1000);   // 移到目标显示器工作区左上
    CHECK_EQ(S.Bounds.Y, 0);
    CHECK_EQ(S.Bounds.Width, 640);
    CHECK_EQ(S.Bounds.Height, 480);
}
