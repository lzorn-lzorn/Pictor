// PlatformNullBackendTests.cpp — headless 后端单元测试(无 SDL).
//
// 覆盖: 能力上报/零显示器/无泵运行/窗口创建(Null 原生句柄)/剪贴板本地
//       存储/光标状态/IME 不支持 —— 验证"无窗口环境引擎其余部分照常工作"
//       这一边界契约.

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/NullBackend.hpp>

#include <string>

namespace {

[[nodiscard]] bool initApp(infra::GenericApplication &App) {
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createNullBackend();
    return App.initialize(std::move(Desc));
}

} // namespace

PICTOR_TEST_CASE(PlatformNullBackendCapabilities) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    PICTOR_CHECK(App.isInitialized());
    PICTOR_CHECK_EQ(App.getBackend()->getName(), std::string{"null"});

    infra::AppCapabilities const& Caps = App.getCapabilities();
    PICTOR_CHECK_EQ(Caps.Backend, infra::EBackendKind::Null);
    PICTOR_CHECK(!Caps.MultiWindow);
    PICTOR_CHECK(!Caps.NativePump);
    PICTOR_CHECK(!Caps.SafeAreaInsets);
    PICTOR_CHECK(!Caps.SuspendResume);

    // 无显示器
    auto &Monitors = App.getMonitorManager();
    PICTOR_CHECK_EQ(Monitors.getCount(), uint32_t{0});
    PICTOR_CHECK_EQ(Monitors.getPrimaryMonitor(), infra::InvalidMonitor);

    // 无泵环境下 pump + drain 安全(无事件)
    auto &Events = App.getEventSource();
    Events.pump(infra::EPumpPolicy::Poll);
    size_t Count = 0;
    for (infra::PlatformEvent const& Event : Events.drain()) {
        (void)Event;
        ++Count;
    }
    PICTOR_CHECK_EQ(Count, size_t{0});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformNullBackendWindow) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Windows = App.getWindowManager();

    infra::WindowDescriptor Desc;
    Desc.Title  = "Headless Window";
    Desc.Bounds = infra::Rectangle{0, 0, 1024, 768};
    infra::WindowRef const Window = Windows.createWindow(Desc);
    PICTOR_CHECK_NE(Window, infra::InvalidWindow);
    PICTOR_CHECK(Windows.isWindowValid(Window));

    infra::WindowState const State = Windows.getState(Window);
    PICTOR_CHECK_EQ(State.Bounds.Width, int32_t{1024});
    PICTOR_CHECK_EQ(State.PixelWidth, uint32_t{1024});
    PICTOR_CHECK(State.Visible);

    // 原生句柄: Null 标签(RHI 据此得知无可渲染目标)
    infra::NativeWindowHandle const Handle = Windows.getNativeHandle(Window);
    PICTOR_CHECK_EQ(Handle.Backend, infra::EBackendKind::Null);
    PICTOR_CHECK_EQ(Handle.Handle, nullptr);

    PICTOR_CHECK(Windows.destroyWindow(Window));
    PICTOR_CHECK(!Windows.isWindowValid(Window));
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformNullBackendServices) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Services = App.getServices();

    // 剪贴板: headless 下本地存储往返
    PICTOR_CHECK(Services.setClipboardText("headless clipboard"));
    PICTOR_CHECK(Services.hasClipboardText());
    PICTOR_CHECK_EQ(Services.getClipboardText(), std::string{"headless clipboard"});

    // 光标: 状态可跟踪(无系统光标)
    PICTOR_CHECK(Services.showCursor(false));
    PICTOR_CHECK(!Services.isCursorVisible());
    PICTOR_CHECK(Services.showCursor(true));
    PICTOR_CHECK(Services.isCursorVisible());

    // IME: 不支持
    infra::WindowDescriptor Desc;
    Desc.Bounds = infra::Rectangle{0, 0, 320, 240};
    infra::WindowRef const Window = App.getWindowManager().createWindow(Desc);
    PICTOR_CHECK(!Services.startTextInput(Window, infra::Rectangle{0, 0, 10, 10}));
    PICTOR_CHECK(!Services.isTextInputActive(Window));
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformNullBackendShutdownIdempotent) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    App.shutdown();
    App.shutdown();
    PICTOR_CHECK(!App.isInitialized());

    // 关闭后调用 → NotInitialized
    auto &Windows = App.getWindowManager();
    PICTOR_CHECK_EQ(Windows.createWindow(infra::WindowDescriptor{}), infra::InvalidWindow);
    PICTOR_CHECK_EQ(Windows.lastError().Code, infra::EStatus::NotInitialized);

    // 关闭后重新初始化
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createNullBackend();
    PICTOR_CHECK(App.initialize(std::move(Desc)));
    PICTOR_CHECK(App.isInitialized());
    App.shutdown();
}
