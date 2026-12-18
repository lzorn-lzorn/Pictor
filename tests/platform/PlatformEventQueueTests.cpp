// PlatformEventQueueTests.cpp — 事件队列单元测试(前端, 无 SDL).
//
// 覆盖: 优先级分带输出(应用 > 窗口 > 输入 > 显示器/设备)/ 带内 FIFO /
//       过滤掩码 / seq 单调 / stamp 单调 / 多线程投递 / 统计计数.

#include "TestFramework.h"

#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/NullBackend.hpp>

#include <algorithm>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

/// @brief 构造指定类型的事件(负载与类型匹配).
[[nodiscard]] infra::PlatformEvent makeEvent(infra::EEventType Type) {
    infra::PlatformEvent Event;
    Event.Type = Type;
    switch (Type) {
        case infra::EEventType::PointerMoved:
            Event.Payload = infra::PointerMovePayload{};
            break;
        case infra::EEventType::PointerDown:
            Event.Payload = infra::PointerButtonPayload{};
            break;
        case infra::EEventType::KeyDown:
            Event.Payload = infra::KeyPayload{};
            break;
        case infra::EEventType::WindowMoved:
            Event.Payload = infra::WindowMovePayload{};
            break;
        case infra::EEventType::MonitorConnected:
            Event.Payload = infra::MonitorPayload{};
            break;
        default:
            break;
    }
    return Event;
}

/// @brief 初始化一个 Null 后端应用(无显示器/窗口事件, 队列纯净).
[[nodiscard]] bool initApp(infra::GenericApplication &App) {
    infra::AppInitDescriptor Desc;
    Desc.Backend = infra::platform::createNullBackend();
    return App.initialize(std::move(Desc));
}

/// @brief 取出全部事件(拷贝, 脱离 span 生命周期).
[[nodiscard]] std::vector<infra::PlatformEvent> drainAll(infra::IEventSource &Events) {
    std::vector<infra::PlatformEvent> Out;
    for (infra::PlatformEvent const &Event : Events.drain()) {
        Out.push_back(Event);
    }
    return Out;
}

} // namespace

PICTOR_TEST_CASE(PlatformEventQueuePriorityBands) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Events = App.getEventSource();

    // 逆带序投递: 期望输出 应用(0) > 窗口(1) > 输入(2) > 显示器(3)
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::MonitorConnected)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::PointerMoved)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::WindowMoved)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::AppActive)));

    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{4});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::AppActive);
    PICTOR_CHECK_EQ(Drained[1].Type, infra::EEventType::WindowMoved);
    PICTOR_CHECK_EQ(Drained[2].Type, infra::EEventType::PointerMoved);
    PICTOR_CHECK_EQ(Drained[3].Type, infra::EEventType::MonitorConnected);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformEventQueueBandFifoOrder) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Events = App.getEventSource();

    // 同带内 FIFO: 三次输入事件保持投递顺序
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::KeyDown)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::PointerDown)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::PointerMoved)));

    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{3});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::KeyDown);
    PICTOR_CHECK_EQ(Drained[1].Type, infra::EEventType::PointerDown);
    PICTOR_CHECK_EQ(Drained[2].Type, infra::EEventType::PointerMoved);
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformEventQueueFilterMask) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Events = App.getEventSource();

    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::KeyDown)));
    PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::WindowMoved)));

    // 过滤掉 KeyDown
    uint64_t const KeyBit = uint64_t{1} << static_cast<uint16_t>(infra::EEventType::KeyDown);
    Events.setEventFilter(infra::EventFilterAll & ~KeyBit);
    PICTOR_CHECK_EQ(Events.getEventFilter(), infra::EventFilterAll & ~KeyBit);

    auto Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{1});
    PICTOR_CHECK_EQ(Drained[0].Type, infra::EEventType::WindowMoved);

    // 复位掩码后队列已空
    Events.setEventFilter(infra::EventFilterAll);
    Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{0});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformEventQueueSequenceAndStamp) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Events = App.getEventSource();

    constexpr int EventCount = 64;
    for (int Index = 0; Index < EventCount; ++Index) {
        PICTOR_CHECK(Events.post(makeEvent(infra::EEventType::KeyDown)));
    }

    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{EventCount});

    // 全部为带 2, 输出保持投递顺序 → seq 严格递增
    for (int Index = 0; Index < EventCount; ++Index) {
        PICTOR_CHECK_EQ(Drained[Index].Seq, static_cast<uint64_t>(Index));
        PICTOR_CHECK(Drained[Index].Stamp > 0);
        if (Index > 0) {
            PICTOR_CHECK(Drained[Index].Stamp >= Drained[Index - 1].Stamp);
        }
    }

    infra::EventSourceStats const Stats = Events.getStats();
    PICTOR_CHECK_EQ(Stats.Posted, uint64_t{EventCount});
    PICTOR_CHECK_EQ(Stats.Dropped, uint64_t{0});
    PICTOR_CHECK_EQ(Stats.Drained, uint64_t{EventCount});
    App.shutdown();
}

PICTOR_TEST_CASE(PlatformEventQueueThreadSafePost) {
    infra::GenericApplication App;
    PICTOR_CHECK(initApp(App));
    auto &Events = App.getEventSource();

    constexpr int ThreadCount = 4;
    constexpr int PerThread  = 250;
    std::vector<std::thread> Threads;
    for (int T = 0; T < ThreadCount; ++T) {
        Threads.emplace_back([&Events]() {
            for (int Index = 0; Index < PerThread; ++Index) {
                (void)Events.post(makeEvent(infra::EEventType::KeyDown));
            }
        });
    }
    for (auto &Thread : Threads) {
        Thread.join();
    }

    auto const Drained = drainAll(Events);
    PICTOR_CHECK_EQ(Drained.size(), size_t{ThreadCount * PerThread});

    // seq 集合无重复且覆盖 [0, N)
    std::vector<uint64_t> Seq;
    Seq.reserve(Drained.size());
    for (infra::PlatformEvent const &Event : Drained) {
        Seq.push_back(Event.Seq);
    }
    std::ranges::sort(Seq);
    bool Unique = std::ranges::adjacent_find(Seq) == Seq.end();
    PICTOR_CHECK(Unique);
    PICTOR_CHECK_EQ(Seq.front(), uint64_t{0});
    PICTOR_CHECK_EQ(Seq.back(), uint64_t{ThreadCount * PerThread - 1});
    App.shutdown();
}
