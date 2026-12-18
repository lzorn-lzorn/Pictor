// PlatformWindowTests.cpp — 窗口管理器单元测试(Mock 后端, 无 SDL).
//
// 覆盖: 创建/状态快照/属性命令/全屏/焦点/销毁/句柄失效/代际防 ABA /
//       参数校验/安全区与软键盘遮挡/错误槽生命周期.

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/MockBackend.hpp>

#include <cstdint>
#include <vector>

namespace {

/// @brief 初始化 Mock 后端应用并返回其引用.
[[nodiscard]] bool initApp(infra::GenericApplication &App,
                           infra::platform::MockBackend *&OutMock) {
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createMockBackend();
    if (!App.initialize(std::move(Desc))) {
        return false;
    }
    OutMock = static_cast<infra::platform::MockBackend *>(App.getBackend());
    return OutMock != nullptr;
}

/// @brief 取出全部事件并清空队列(跳过初始化时对账产生的 MonitorConnected).
void flushEvents(infra::IEventSource &Events) {
    for (infra::PlatformEvent const &Event : Events.drain()) {
        (void)Event;
    }
}

/// @brief 取出全部事件(拷贝).
[[nodiscard]] std::vector<infra::PlatformEvent> drainAll(infra::IEventSource &Events) {
    std::vector<infra::PlatformEvent> Out;
    for (infra::PlatformEvent const &Event : Events.drain()) {
        Out.push_back(Event);
    }
    return Out;
}

/// @brief 建一个 800×600 的测试窗口.
[[nodiscard]] infra::WindowRef makeWindow(infra::IWindowManager &Windows) {
    infra::WindowDescriptor Desc;
    Desc.Title  = "Test Window";
    Desc.Bounds = infra::Rectangle{100, 50, 800, 600};
    return Windows.createWindow(Desc);
}

} // namespace

PICTOR_TEST_CASE(PlatformWindowCreateAndState) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();
    auto &Events  = App.getEventSource();
    flushEvents(Events);  // 清掉初始化对账产生的 MonitorConnected

    infra::WindowRef const Window = makeWindow(Windows);
    PICTOR_CHECK_NE(Window, infra::InvalidWindow);
    PICTOR_CHECK(Windows.isWindowValid(Window));
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::Ok);

    infra::WindowState const State = Windows.getState(Window);
    PICTOR_CHECK_EQ(State.Bounds.X, int32_t{100});
    PICTOR_CHECK_EQ(State.Bounds.Y, int32_t{50});
    PICTOR_CHECK_EQ(State.Bounds.Width, int32_t{800});
    PICTOR_CHECK_EQ(State.Bounds.Height, int32_t{600});
    PICTOR_CHECK_EQ(State.PixelWidth, uint32_t{800});
    PICTOR_CHECK_EQ(State.PixelHeight, uint32_t{600});
    PICTOR_CHECK(State.Visible);
    PICTOR_CHECK(!State.Focused);

    // 创建事件
    auto Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::WindowCreated);
    PICTOR_CHECK_EQ(Drained[0].Window, Window);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowCommandsAndEvents) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();
    auto &Events  = App.getEventSource();

    infra::WindowRef const Window = makeWindow(Windows);
    PICTOR_CHECK_NE(Window, infra::InvalidWindow);
    flushEvents(Events);

    // 标题 / 尺寸 / 全屏
    PICTOR_CHECK(Windows.setTitle(Window, "Renamed"));
    PICTOR_CHECK(Windows.setBounds(Window, infra::Rectangle{0, 0, 640, 480}));
    infra::WindowState State = Windows.getState(Window);
    PICTOR_CHECK_EQ(State.Bounds.Width, int32_t{640});
    PICTOR_CHECK_EQ(State.Bounds.Height, int32_t{480});

    PICTOR_CHECK(Windows.setFullscreen(Window, infra::EFullscreenMode::Borderless, infra::InvalidMonitor));
    State = Windows.getState(Window);
    PICTOR_CHECK(State.Fullscreen);

    // 模拟系统产生的事件: 移动 + 缩放 + 焦点
    auto Drained = drainAll(Events);
    bool SawMoved = false;
    bool SawResized = false;
    for (infra::PlatformEvent const &Event : Drained) {
        PICTOR_CHECK_EQ(Event.Window, Window);
        if (Event.Type == infra::EEventType::WindowMoved) {
            SawMoved = true;
        }
        if (Event.Type == infra::EEventType::WindowResized) {
            SawResized = true;
        }
    }
    PICTOR_CHECK(SawMoved);
    PICTOR_CHECK(SawResized);

    // 焦点
    PICTOR_CHECK(Windows.raiseWindow(Window));
    PICTOR_CHECK(Windows.getState(Window).Focused);
    PICTOR_CHECK_EQ(Windows.getFocusedWindow(), Window);
    Drained = drainAll(Events);
    bool SawFocus = false;
    for (infra::PlatformEvent const &Event : Drained) {
        if (Event.Type == infra::EEventType::WindowFocusGained) {
            SawFocus = true;
        }
    }
    PICTOR_CHECK(SawFocus);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowDestroyAndStaleHandle) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();
    auto &Events  = App.getEventSource();

    infra::WindowRef const Window = makeWindow(Windows);
    flushEvents(Events);

    PICTOR_CHECK(Windows.destroyWindow(Window));
    PICTOR_CHECK(!Windows.isWindowValid(Window));

    // 销毁事件
    auto Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::WindowDestroyed);
    PICTOR_CHECK_EQ(Drained[0].Window, Window);

    // 旧句柄上的一切操作 → InvalidHandle
    PICTOR_CHECK(!Windows.setTitle(Window, "Stale"));
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidHandle);
    PICTOR_CHECK(!Windows.setBounds(Window, infra::Rectangle{0, 0, 100, 100}));
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidHandle);
    PICTOR_CHECK(!Windows.destroyWindow(Window));
    PICTOR_CHECK_EQ(Windows.getState(Window).Bounds.Width, int32_t{0});
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidHandle);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowHandleNoAba) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();

    infra::WindowRef const First = makeWindow(Windows);
    PICTOR_CHECK(Windows.destroyWindow(First));
    infra::WindowRef const Second = makeWindow(Windows);
    PICTOR_CHECK_NE(Second, infra::InvalidWindow);

    // 索引被复用, 但旧句柄因代数递增永远失效
    PICTOR_CHECK(!Windows.isWindowValid(First));
    PICTOR_CHECK(Windows.isWindowValid(Second));
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowDescriptorValidation) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();

    // 尺寸必须为正
    infra::WindowDescriptor BadSize;
    BadSize.Bounds = infra::Rectangle{0, 0, 0, 720};
    PICTOR_CHECK_EQ(Windows.createWindow(BadSize), infra::InvalidWindow);
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidArgument);

    // Min > Max 非法
    infra::WindowDescriptor BadMinMax;
    BadMinMax.Bounds    = infra::Rectangle{0, 0, 800, 600};
    BadMinMax.MinWidth  = 1024;
    BadMinMax.MaxWidth  = 800;
    PICTOR_CHECK_EQ(Windows.createWindow(BadMinMax), infra::InvalidWindow);
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidArgument);

    // 未初始化平台 → NotInitialized
    infra::GenericApplication Uninitialized;
    PICTOR_CHECK_EQ(Uninitialized.getWindowManager().createWindow(
                        infra::WindowDescriptor{}),
                    infra::InvalidWindow);
    PICTOR_CHECK_EQ(Uninitialized.getWindowManager().lastError().Code,
                    infra::EStatus::NotInitialized);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowSafeAreaAndKeyboardInsets) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();

    // 能力标志: Mock 模拟移动端安全区
    PICTOR_CHECK(App.getCapabilities().SafeAreaInsets);
    PICTOR_CHECK(App.getCapabilities().KeyboardInsets);

    infra::WindowRef const Window = makeWindow(Windows);

    // 初始为零
    infra::SafeAreaInsets const Zero = Windows.getSafeArea(Window);
    PICTOR_CHECK_EQ(Zero.Top, int32_t{0});

    // 脚本化安全区(模拟刘海/圆角)
    infra::SafeAreaInsets Insets;
    Insets.Top    = 47;
    Insets.Left   = 12;
    Insets.Bottom = 34;
    Insets.Right  = 12;
    Mock->scriptSafeArea(Insets);
    infra::SafeAreaInsets const Got = Windows.getSafeArea(Window);
    PICTOR_CHECK_EQ(Got.Top, int32_t{47});
    PICTOR_CHECK_EQ(Got.Left, int32_t{12});
    PICTOR_CHECK_EQ(Got.Bottom, int32_t{34});
    PICTOR_CHECK_EQ(Got.Right, int32_t{12});

    // 脚本化软键盘遮挡
    infra::KeyboardInsets Keyboard;
    Keyboard.Bottom = 300;
    Mock->scriptKeyboardInsets(Keyboard);
    PICTOR_CHECK_EQ(Windows.getKeyboardInsets(Window).Bottom, int32_t{300});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformWindowNativeHandleKind) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows = App.getWindowManager();

    infra::WindowRef const Window = makeWindow(Windows);
    infra::NativeWindowHandle const Handle = Windows.getNativeHandle(Window);
    PICTOR_CHECK_EQ(Handle.Backend, infra::EBackendKind::Mock);

    // 销毁后句柄查询失败
    PICTOR_CHECK(Windows.destroyWindow(Window));
    infra::NativeWindowHandle const Stale = Windows.getNativeHandle(Window);
    PICTOR_CHECK_EQ(Stale.Backend, infra::EBackendKind::Null);
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::InvalidHandle);
    App.shutdown();
}
