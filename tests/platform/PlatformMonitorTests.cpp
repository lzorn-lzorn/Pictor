// PlatformMonitorTests.cpp — 显示器管理器单元测试(Mock 后端, 无 SDL).
//
// 覆盖: 初始对账(Connected)/属性快照/主显示器/窗口归属/热插拔拔出与接入/
//       旧句柄失效/DPI 变化(PropertiesChanged)/显示模式列表.

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/MockBackend.hpp>

#include <cstdint>
#include <vector>

namespace {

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

[[nodiscard]] std::vector<infra::PlatformEvent> drainAll(infra::IEventSource &Events) {
    std::vector<infra::PlatformEvent> Out;
    for (infra::PlatformEvent const &Event : Events.drain()) {
        Out.push_back(Event);
    }
    return Out;
}

} // namespace

PICTOR_TEST_CASE(PlatformMonitorInitialSnapshot) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Monitors = App.getMonitorManager();
    auto &Events   = App.getEventSource();

    PICTOR_CHECK_EQ(Monitors.getCount(), uint32_t{1});
    infra::MonitorRef const Primary = Monitors.getPrimaryMonitor();
    PICTOR_CHECK_NE(Primary, infra::InvalidMonitor);
    PICTOR_CHECK(Monitors.isMonitorValid(Primary));

    infra::MonitorProperties const Props = Monitors.getProperties(Primary);
    PICTOR_CHECK_EQ(Props.Bounds.Width, int32_t{1920});
    PICTOR_CHECK_EQ(Props.Bounds.Height, int32_t{1080});
    PICTOR_CHECK_EQ(Props.WorkArea.Width, int32_t{1920});
    PICTOR_CHECK(Props.Primary);
    PICTOR_CHECK_EQ(Props.Name, std::string{"Mock Display 0"});

    // 初始对账发出 MonitorConnected
    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::MonitorConnected);
    PICTOR_CHECK_EQ(Drained[0].monitor().Monitor, Primary);

    // 显示模式列表
    std::vector<infra::DisplayMode> const Modes = Monitors.getDisplayModes(Primary);
    PICTOR_CHECK_EQ(Modes.size(), size_t{1});
    PICTOR_CHECK_EQ(Modes[0].Width, uint32_t{1920});
    PICTOR_CHECK_EQ(Modes[0].Height, uint32_t{1080});
    PICTOR_CHECK_EQ(Modes[0].RefreshHz, uint32_t{60});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformMonitorHotplugDetachAndAttach) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Monitors = App.getMonitorManager();
    auto &Events   = App.getEventSource();

    infra::MonitorRef const OldRef = Monitors.getPrimaryMonitor();
    PICTOR_CHECK_NE(OldRef, infra::InvalidMonitor);
    (void)drainAll(Events);  // 清掉初始 Connected

    // 拔出: pump → 对账 → MonitorDisconnected + 句柄失效
    Mock->scriptDetachMonitor();
    Events.pump(infra::EPumpPolicy::Poll);
    auto Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::MonitorDisconnected);
    PICTOR_CHECK_EQ(Drained[0].monitor().Monitor, OldRef);

    PICTOR_CHECK_EQ(Monitors.getCount(), uint32_t{0});
    PICTOR_CHECK_EQ(Monitors.getPrimaryMonitor(), infra::InvalidMonitor);
    PICTOR_CHECK(!Monitors.isMonitorValid(OldRef));
    PICTOR_CHECK_EQ(Monitors.getProperties(OldRef).Bounds.Width, int32_t{0});
    PICTOR_CHECK_EQ(Monitors.lastError().Code, infra::EStatus::InvalidHandle);

    // 接入: 新句柄 + MonitorConnected
    Mock->scriptAttachMonitor();
    Events.pump(infra::EPumpPolicy::Poll);
    Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::MonitorConnected);
    PICTOR_CHECK_NE(Drained[0].monitor().Monitor, infra::InvalidMonitor);
    PICTOR_CHECK_EQ(Monitors.getCount(), uint32_t{1});
    PICTOR_CHECK(!Monitors.isMonitorValid(OldRef));  // 旧句柄不复用
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformMonitorPropertiesChanged) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Monitors = App.getMonitorManager();
    auto &Events   = App.getEventSource();

    infra::MonitorRef const Ref = Monitors.getPrimaryMonitor();
    (void)drainAll(Events);

    // DPI 变化: 拓扑版本号递增 → 对账 → PropertiesChanged
    Mock->scriptMonitorDpi(2.0f);
    Events.pump(infra::EPumpPolicy::Poll);
    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::MonitorPropertiesChanged);
    PICTOR_CHECK_EQ(Drained[0].monitor().Monitor, Ref);
    PICTOR_CHECK_EQ(Monitors.getProperties(Ref).DpiScale, 2.0f);

    // 无变化的 pump 不产生事件
    Events.pump(infra::EPumpPolicy::Poll);
    PICTOR_CHECK_EQ(drainAll(Events).size(), size_t{0});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformMonitorOfWindow) {
    infra::GenericApplication App;
    infra::platform::MockBackend *Mock = nullptr;
    PICTOR_CHECK(initApp(App, Mock));
    auto &Windows  = App.getWindowManager();
    auto &Monitors = App.getMonitorManager();

    infra::WindowDescriptor Desc;
    Desc.Bounds = infra::Rectangle{0, 0, 800, 600};
    infra::WindowRef const Window = Windows.createWindow(Desc);
    PICTOR_CHECK_NE(Window, infra::InvalidWindow);
    PICTOR_CHECK_EQ(Monitors.getMonitorOfWindow(Window), Monitors.getPrimaryMonitor());

    // 窗口句柄无效
    PICTOR_CHECK_EQ(Monitors.getMonitorOfWindow(infra::InvalidWindow), infra::InvalidMonitor);
    PICTOR_CHECK_EQ(Monitors.lastError().Code, infra::EStatus::InvalidHandle);
    App.shutdown();
}
