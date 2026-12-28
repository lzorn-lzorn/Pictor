// PlatformEventBusTests.cpp — 平台事件总线接入测试(方案 B; Mock 后端
// headless, 无 SDL 依赖).
//
// 覆盖契约:
//   * 初始化接线: 总线创建 + 13 类事件声明 + 平台模块注册 + 内省可见;
//   * 类型化输入扇出: KeyDown → KeyDownEvent(负载/Window/Stamp/Seq 透传);
//   * 非输入整包广播: WindowResized → PlatformEvent, 输入不重复进整包;
//   * consumed 截断: 具备发布资格的订阅者置位 Consumed 停止后续扇出;
//   * 过滤掩码: 队列 drain 过滤后总线订阅者不可见;
//   * 延迟释放点: drain 只转投, flushAll 才派发;
//   * 延迟环顺序: 同一 drain 批次按带内 FIFO 顺序派发;
//   * 拆除与重建: shutdown 移除总线, 再初始化可重新接线.

#include "TestHarness.hpp"

#include <infra/eventbus/EventHub.hpp>
#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/IEventSource.hpp>
#include <infra/platform/PlatformEventBus.hpp>
#include <infra/platform/backends/MockBackend.hpp>

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace infra;

/// @brief 平台测试基座: GenericApplication + Mock 后端 + 已接线总线.
struct Fixture {
    GenericApplication App;

    Fixture() {
        AppInitDescriptor Desc;
        Desc.Backend = platform::createMockBackend();
        REQUIRE(App.initialize(std::move(Desc)));
        // 基线排空: 初始化期事件(显示器对账 MonitorConnected 等)先清掉,
        // 订阅前计数从零开始.
        frame();
    }

    [[nodiscard]] PlatformEventBus* Bus() { return App.getEventBus(); }
    [[nodiscard]] IEventSource& Events() { return App.getEventSource(); }

    /// @brief 投递合成事件(post 路径: Stamp/Seq 由队列填充).
    void post(PlatformEvent Event) {
        REQUIRE(Events().post(std::move(Event)));
    }

    /// @brief 本帧: drain(队列过滤 + 分带 + 总线转投)→ flushAll(唯一释放点).
    void frame() {
        (void)Events().drain();
        (void)EventHub::self().flushAll();
    }

    /// @brief 合成按键事件.
    static PlatformEvent makeKeyDown(uint32_t KeyCode, WindowRef Window = InvalidWindow) {
        PlatformEvent E;
        E.Type   = EEventType::KeyDown;
        E.Window = Window;
        E.Payload = KeyPayload{.Device = 7,
                               .ScanCode = static_cast<uint32_t>(KeyCode + 100),
                               .KeyCode = KeyCode,
                               .Key = EKey::A,
                               .Modifiers = 1,
                               .Repeat = false};
        return E;
    }

    /// @brief 合成窗口尺寸事件.
    static PlatformEvent makeResized(int32_t Width, int32_t Height) {
        PlatformEvent E;
        E.Type   = EEventType::WindowResized;
        E.Payload = WindowSizePayload{Width, Height};
        return E;
    }
};

/// @brief 事件名后缀匹配(编译器差异: MSVC 带 struct 前缀已被剥离).
bool endsWith(std::string_view Name, std::string_view Suffix) {
    return Name.size() >= Suffix.size() &&
           Name.substr(Name.size() - Suffix.size()) == Suffix;
}

} // namespace

// ============================ 接线 ===========================================

TEST_CASE(BusWiringOnInitialize) {
    Fixture F;

    PlatformEventBus* Bus = F.Bus();
    REQUIRE(Bus != nullptr);
    CHECK(Bus->isValid());
    CHECK(Bus->moduleId().Index != 0xFFFFFFFFu);

    // 内省: 13 类事件已声明, 平台模块持有发布资格.
    BusDebugInfo Info = Bus->dump();
    CHECK_EQ(Info.Tag, std::string("Platform"));
    CHECK_EQ(Info.Events.size(), size_t{13});

    bool FoundKeyDown = false;
    bool FoundSystem  = false;
    for (EventDebugEntry const& Entry : Info.Events) {
        if (endsWith(Entry.EventName, "KeyDownEvent")) {
            FoundKeyDown = true;
            bool HasPlatformPublisher = false;
            for (std::string const& Name : Entry.PublisherNames) {
                if (Name == "Infra.Platform") {
                    HasPlatformPublisher = true;
                }
            }
            CHECK(HasPlatformPublisher);
        }
        if (endsWith(Entry.EventName, "PlatformEvent")) {
            FoundSystem = true;
        }
    }
    CHECK(FoundKeyDown);
    CHECK(FoundSystem);
}

// ============================ 类型化输入扇出 ==================================

TEST_CASE(TypedInputFanoutDeliversPayload) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.Listener");

    uint32_t GotCode = 0;
    uint64_t GotSeq  = 0;
    EventStamp GotStamp = 0;
    WindowRef GotWindow = InvalidWindow;
    int Calls = 0;

    {
        auto H = F.Bus()->view().subscribe<KeyDownEvent>(Listener,
            [&](KeyDownEvent const& E) {
                ++Calls;
                GotCode   = E.Payload.KeyCode;
                GotSeq    = E.Seq;
                GotStamp  = E.Stamp;
                GotWindow = E.Window;
            });
        CHECK(H.isActive());

        F.post(F.makeKeyDown(30));
        F.frame();

        CHECK_EQ(Calls, 1);
        CHECK_EQ(GotCode, 30u);
        CHECK(GotStamp > 0);
        CHECK_EQ(GotWindow, InvalidWindow);

        // 第二枚: Seq 单调递增(队列全局序号透传).
        uint64_t const FirstSeq = GotSeq;
        F.post(F.makeKeyDown(31));
        F.frame();
        CHECK_EQ(Calls, 2);
        CHECK_EQ(GotCode, 31u);
        CHECK(GotSeq > FirstSeq);

        H.reset();   // 幂等退订
        CHECK(!H.isActive());
    }
    // 句柄析构后不再送达.
    F.post(F.makeKeyDown(32));
    F.frame();
    CHECK_EQ(Calls, 2);
}

// ============================ 非输入整包广播 ==================================

TEST_CASE(NonInputBroadcastNoDuplication) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.BroadcastListener");

    int SystemCalls  = 0;
    int KeyDownCalls = 0;
    EEventType LastSystemType = EEventType::None;

    // 句柄须存活至测试结束(最后副本析构即自动退订).
    auto SystemHandle = F.Bus()->view().subscribe<PlatformEvent>(Listener,
        [&](PlatformEvent const& E) { ++SystemCalls; LastSystemType = E.Type; });
    auto KeyDownHandle = F.Bus()->view().subscribe<KeyDownEvent>(Listener,
        [&](KeyDownEvent const&) { ++KeyDownCalls; });
    CHECK(SystemHandle.isActive());
    CHECK(KeyDownHandle.isActive());

    // 非输入事件 → 整包广播; 类型化输入订阅者不收.
    F.post(F.makeResized(1280, 720));
    F.frame();
    CHECK_EQ(SystemCalls, 1);
    CHECK(LastSystemType == EEventType::WindowResized);
    CHECK_EQ(KeyDownCalls, 0);

    // 输入事件 → 类型化事件; 不重复出现在整包广播中.
    F.post(F.makeKeyDown(30));
    F.frame();
    CHECK_EQ(KeyDownCalls, 1);
    CHECK_EQ(SystemCalls, 1);
}

// ============================ consumed 截断 ===================================

TEST_CASE(InterruptibleConsumedStopsFanout) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Consumer = Hub.registerModule("Test.Consumer");
    ModuleId const Observer = Hub.registerModule("Test.Observer");

    // 消费权随发布资格: 先授予, 再挂可消费回调.
    auto ConsumerPub = F.Bus()->grantPublisher<KeyDownEvent>(Consumer);
    CHECK(ConsumerPub.isValid());

    int ConsumerCalls = 0;
    int ObserverCalls = 0;

    // 挂接顺序 = 扇出顺序: 消费者在前, 置位 Consumed 截断后续扇出.
    // 句柄须存活至测试结束(最后副本析构即自动退订).
    auto ConsumerHandle = F.Bus()->view().subscribe<KeyDownEvent>(Consumer,
        [&](KeyDownEvent const&, bool& Consumed) {
            ++ConsumerCalls;
            Consumed = true;
        });
    auto ObserverHandle = F.Bus()->view().subscribe<KeyDownEvent>(Observer,
        [&](KeyDownEvent const&) { ++ObserverCalls; });
    CHECK(ConsumerHandle.isActive());
    CHECK(ObserverHandle.isActive());

    F.post(F.makeKeyDown(30));
    F.frame();

    CHECK_EQ(ConsumerCalls, 1);
    CHECK_EQ(ObserverCalls, 0);
}

// ============================ 过滤掩码 ========================================

TEST_CASE(FilterMaskHidesFromBus) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.FilterListener");

    int Calls = 0;
    auto Handle = F.Bus()->view().subscribe<KeyDownEvent>(Listener,
        [&](KeyDownEvent const&) { ++Calls; });
    CHECK(Handle.isActive());

    // 过滤 KeyDown: 队列 drain 丢弃, 总线订阅者不可见.
    uint64_t const Mask = EventFilterAll & ~(1ull << static_cast<uint16_t>(EEventType::KeyDown));
    F.Events().setEventFilter(Mask);
    F.post(F.makeKeyDown(30));
    F.frame();
    CHECK_EQ(Calls, 0);

    // 掩码恢复: 事件重新可见.
    F.Events().setEventFilter(EventFilterAll);
    F.post(F.makeKeyDown(31));
    F.frame();
    CHECK_EQ(Calls, 1);
}

// ============================ 延迟释放点 =======================================

TEST_CASE(FlushIsTheSingleReleasePoint) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.DeferredListener");

    int Calls = 0;
    auto Handle = F.Bus()->view().subscribe<KeyDownEvent>(Listener,
        [&](KeyDownEvent const&) { ++Calls; });
    CHECK(Handle.isActive());

    F.post(F.makeKeyDown(30));
    (void)F.Events().drain();   // 转投(emitDeferred)已完成, 但未 flush
    CHECK_EQ(Calls, 0);

    (void)Hub.flushAll();       // 唯一释放点: 延迟环派发
    CHECK_EQ(Calls, 1);
}

// ============================ 批次顺序 ========================================

TEST_CASE(DrainBatchOrderPreserved) {
    Fixture F;
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.OrderListener");

    std::vector<int> Order;   // 1 = 系统整包, 2 = KeyDown, 3 = KeyUp
    auto SystemHandle = F.Bus()->view().subscribe<PlatformEvent>(Listener,
        [&](PlatformEvent const&) { Order.push_back(1); });
    auto KeyDownHandle = F.Bus()->view().subscribe<KeyDownEvent>(Listener,
        [&](KeyDownEvent const&) { Order.push_back(2); });
    auto KeyUpHandle = F.Bus()->view().subscribe<KeyUpEvent>(Listener,
        [&](KeyUpEvent const&) { Order.push_back(3); });

    // 同一 drain 批次: 延迟环按转投顺序(FIFO)派发.
    F.post(F.makeResized(1280, 720));
    F.post(F.makeKeyDown(30));
    PlatformEvent KeyUp = F.makeKeyDown(30);
    KeyUp.Type = EEventType::KeyUp;
    F.post(std::move(KeyUp));
    F.frame();

    REQUIRE(Order.size() == 3);
    CHECK_EQ(Order[0], 1);
    CHECK_EQ(Order[1], 2);
    CHECK_EQ(Order[2], 3);
}

// ============================ 拆除与重建 =======================================

TEST_CASE(BusTeardownAndReinit) {
    {
        Fixture F;
        REQUIRE(F.Bus() != nullptr);
        // 拆除: shutdown 后接入实例失效, 总线从注册中心移除.
        F.App.shutdown();
        CHECK(F.Bus() == nullptr);
    }

    // 重建: 新实例重新接线(createBus 重新创建, owner 线程 = 当前线程).
    Fixture F2;
    REQUIRE(F2.Bus() != nullptr);
    auto& Hub = EventHub::self();
    ModuleId const Listener = Hub.registerModule("Test.ReinitListener");

    int Calls = 0;
    auto Handle = F2.Bus()->view().subscribe<KeyDownEvent>(Listener,
        [&](KeyDownEvent const&) { ++Calls; });
    CHECK(Handle.isActive());

    F2.post(F2.makeKeyDown(30));
    F2.frame();
    CHECK_EQ(Calls, 1);
}
