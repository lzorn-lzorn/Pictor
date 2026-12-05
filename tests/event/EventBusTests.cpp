// EventBusTests.cpp — 事件总线单元测试(双总线架构 + EventSystem 注册中心)。
//
// 覆盖:订阅序 / 退订幂等 / 延迟环水位线 / seq 单调与 inbox 先于延迟环 /
//       可中断 consumed 早停 / 派发中退订(墓碑+清扫)/ 槽位复用防 ABA /
//       超大事件池化与非平凡析构 / 多总线隔离 / 无 RTTI 类型名注册 /
//       句柄拷贝与自动退订 / 零订阅者路径 / 统计 / 溢出丢弃(Release)/
//       EventSystem 按名注册与生命周期。

#include "TestFramework.h"

#include <infra/event/EventBus.hpp>
#include <infra/event/EventSystem.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <thread>
#include <vector>

// 全局作用域类型:用于校验无 RTTI 类型名的注册结果。
struct PictorEventTestGlobal {
    uint32_t Value = 0;
};

namespace PictorEventTest {

struct EPlayerDied {
    uint32_t PlayerId = 0;
    uint32_t KillerId = 0;
};

struct EMouseClick {
    uint32_t X = 0;
    static constexpr bool IsInterruptible = true;  // 可中断事件:UI 优先路由
};

// 超大事件(> 96B):走池化路径。
struct BigEvent {
    uint32_t   Tag = 0;
    std::byte  Blob[200]{};
};

// 内联事件,非平凡析构:验证负载析构被正确调用。
struct DtorProbe {
    static inline int Alive = 0;
    uint32_t Tag = 0;
    DtorProbe() { ++Alive; }
    explicit DtorProbe(uint32_t InTag) : Tag(InTag) { ++Alive; }
    DtorProbe(const DtorProbe& Other) : Tag(Other.Tag) { ++Alive; }
    DtorProbe(DtorProbe&& Other) noexcept : Tag(Other.Tag) { ++Alive; }
    ~DtorProbe() { --Alive; }
};

// 池化 + 非平凡析构的组合路径。
struct BigDtorProbe {
    static inline int Alive = 0;
    uint32_t  Tag = 0;
    std::byte Blob[200]{};
    BigDtorProbe() { ++Alive; }
    explicit BigDtorProbe(uint32_t InTag) : Tag(InTag) { ++Alive; }
    BigDtorProbe(const BigDtorProbe& Other) : Tag(Other.Tag) {
        std::memcpy(Blob, Other.Blob, sizeof(Blob));
        ++Alive;
    }
    BigDtorProbe(BigDtorProbe&& Other) noexcept : Tag(Other.Tag) {
        std::memcpy(Blob, Other.Blob, sizeof(Blob));
        ++Alive;
    }
    ~BigDtorProbe() { --Alive; }
};

struct EDummy {};  // 独立类型:水位线/隔离测试用

} // namespace PictorEventTest

namespace {

using pictor::infra::BusConfig;
using pictor::infra::EventMetaInfo;
using pictor::infra::EventSystem;
using pictor::infra::EventTypeRegistry;
using pictor::infra::SingleThreadEventBus;
using pictor::infra::ThreadSafeEventBus;

using namespace PictorEventTest;

// ---- 订阅序、字段正确性、退订幂等、零订阅者路径 ----
PICTOR_TEST_CASE(EventBus_SubscribeEmitOrderUnsubscribe) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    std::vector<uint32_t> Order;
    uint32_t ReceivedPlayer = 0, ReceivedKiller = 0;

    auto H1 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied& E) {
        Order.push_back(1);
        ReceivedPlayer = E.PlayerId;
        ReceivedKiller = E.KillerId;
    });
    auto H2 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { Order.push_back(2); });

    Bus.emit<EPlayerDied>(7u, 8u);
    PICTOR_CHECK_EQ(Order.size(), 2u);
    if (Order.size() == 2u) {
        PICTOR_CHECK_EQ(Order[0], 1u);
        PICTOR_CHECK_EQ(Order[1], 2u);
    }
    PICTOR_CHECK_EQ(ReceivedPlayer, 7u);
    PICTOR_CHECK_EQ(ReceivedKiller, 8u);

    H2.reset();
    H2.reset();  // 幂等
    Order.clear();
    Bus.emit<EPlayerDied>(1u, 2u);
    PICTOR_CHECK_EQ(Order.size(), 1u);
    PICTOR_CHECK_EQ(Order[0], 1u);

    H1.reset();
    Order.clear();
    Bus.emit<EPlayerDied>(1u, 2u);  // 零订阅者:零成本返回
    PICTOR_CHECK(Order.empty());
}

// ---- 三种订阅形态:自由函数 / 成员函数 / 捕获 lambda ----
struct EventListener {
    uint32_t Count = 0;
    void onDied(const EPlayerDied&) { ++Count; }
};
static uint32_t FreeFnCount = 0;
static void onPlayerDiedFree(const EPlayerDied&) { ++FreeFnCount; }

PICTOR_TEST_CASE(EventBus_SubscribeForms) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    EventListener Listener;
    uint32_t LambdaCount = 0;

    auto H1 = Bus.subscribe<EPlayerDied>(&onPlayerDiedFree);
    auto H2 = Bus.subscribe<EPlayerDied>(&EventListener::onDied, &Listener);
    auto H3 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++LambdaCount; });

    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(FreeFnCount, 1u);
    PICTOR_CHECK_EQ(Listener.Count, 1u);
    PICTOR_CHECK_EQ(LambdaCount, 1u);
    PICTOR_CHECK(H1.active() && H2.active() && H3.active());
}

// ---- 延迟环 + flush 水位线:flush 期间新延迟事件进下一轮 ----
PICTOR_TEST_CASE(EventBus_DeferredWatermark) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t ACount = 0, BCount = 0;
    auto HA = Bus.subscribe<EPlayerDied>([&](const EPlayerDied& E) {
        ++ACount;
        if (E.PlayerId == 1u) {
            Bus.emitDeferred<EDummy>();  // flush 期间入队 → 水位线之后
        }
    });
    auto HB = Bus.subscribe<EDummy>([&](const EDummy&) { ++BCount; });
    (void)HA; (void)HB;  // 句柄须存活至测试结束(RAII:析构即退订)

    Bus.emitDeferred<EPlayerDied>(1u, 0u);
    PICTOR_CHECK_EQ(ACount, 0u);  // 尚未 flush,不派发
    PICTOR_CHECK_EQ(Bus.flush(), 1u);
    PICTOR_CHECK_EQ(ACount, 1u);
    PICTOR_CHECK_EQ(BCount, 0u);  // EDummy 在水位线之后,本轮不派发
    PICTOR_CHECK_EQ(Bus.flush(), 1u);
    PICTOR_CHECK_EQ(BCount, 1u);
}

// ---- 跨线程 inbox + 顺序契约:inbox 先于延迟环,seq 单调 ----
PICTOR_TEST_CASE(EventBus_InboxOrderAndSeq) {
    ThreadSafeEventBus Bus(BusConfig{"test"});
    uint32_t DeferredCount = 0;

    auto HMain = Bus.subscribe<EPlayerDied>([&](const EPlayerDied& E) {
        if (E.KillerId == 0xFFFFu) {
            ++DeferredCount;  // 延迟环事件
        }
    });
    (void)HMain;  // 句柄须存活至测试结束

    // 先入 10 条延迟事件,再让 4 个线程各推 250 条 inbox 事件。
    for (uint32_t I = 0; I < 10; ++I) {
        Bus.emitDeferred<EPlayerDied>(I, 0xFFFFu);
    }
    std::vector<std::thread> Threads;
    for (uint32_t T = 0; T < 4; ++T) {
        Threads.emplace_back([&Bus, T] {
            for (uint32_t I = 0; I < 250; ++I) {
                Bus.pushInbox<EPlayerDied>(I, T);
            }
        });
    }
    for (auto& Thread : Threads) {
        Thread.join();
    }
    PICTOR_CHECK_EQ(Bus.stats().EmittedInbox.load(), 1000u);

    // 顺序契约:inbox(1000)全部先于延迟环(10)。
    uint32_t InboxSeen = 0;
    auto OrderProbe = Bus.subscribe<EPlayerDied>([&](const EPlayerDied& E) {
        if (E.KillerId != 0xFFFFu) {
            ++InboxSeen;
            PICTOR_CHECK_EQ(DeferredCount, 0u);  // 延迟事件尚未开始派发
        }
    });

    const uint32_t Dispatched = Bus.flush();
    PICTOR_CHECK_EQ(Dispatched, 1010u);
    PICTOR_CHECK_EQ(InboxSeen, 1000u);
    PICTOR_CHECK_EQ(DeferredCount, 10u);
    PICTOR_CHECK_EQ(Bus.stats().Dispatched, 1010u);
    (void)OrderProbe;
}

// ---- 可中断事件:置位 Consumed 即停止后续扇出 ----
PICTOR_TEST_CASE(EventBus_InterruptibleConsumed) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t BackCount = 0;
    auto H1 = Bus.subscribe<EMouseClick>(
        [](const EMouseClick&, bool& Consumed) { Consumed = true; });  // UI 命中
    auto H2 = Bus.subscribe<EMouseClick>(
        [&](const EMouseClick&, bool&) { ++BackCount; });              // 游戏逻辑

    Bus.emit<EMouseClick>(5u);
    PICTOR_CHECK_EQ(BackCount, 0u);  // 被消费,后续订阅者收不到

    H1.reset();
    Bus.emit<EMouseClick>(5u);
    PICTOR_CHECK_EQ(BackCount, 1u);  // 无人消费,正常扇出

    // 自由函数形态的可中断回调
    static uint32_t FreeClickCount = 0;
    FreeClickCount = 0;
    auto H3 = Bus.subscribe<EMouseClick>(
        [](const EMouseClick&, bool& C) { C = false; ++FreeClickCount; });
    Bus.emit<EMouseClick>(5u);
    PICTOR_CHECK_EQ(FreeClickCount, 1u);
    PICTOR_CHECK_EQ(BackCount, 2u);
    (void)H3;
}

// ---- 派发中退订:墓碑 + flush 清扫 ----
PICTOR_TEST_CASE(EventBus_UnsubscribeDuringDispatch) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t ACount = 0, BCount = 0;
    pictor::infra::SubscriptionHandle HB;
    bool ResetOnce = false;

    auto HA = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) {
        ++ACount;
        if (!ResetOnce) {
            ResetOnce = true;
            HB.reset();  // 派发中(DispatchDepth > 0)→ 墓碑
        }
    });
    HB = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++BCount; });

    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(ACount, 1u);
    PICTOR_CHECK_EQ(BCount, 0u);  // 同一轮扇出中被墓碑跳过

    (void)Bus.flush();  // 清扫墓碑
    PICTOR_CHECK_GT(Bus.stats().SweptNodes, 0u);

    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(ACount, 2u);
    PICTOR_CHECK_EQ(BCount, 0u);  // 已退订,不再收到
    (void)HA;
}

// ---- 槽位复用防 ABA:旧句柄副本不得影响新订阅 ----
PICTOR_TEST_CASE(EventBus_StaleHandleAfterSlotReuse) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t OldCount = 0, NewCount = 0;

    auto H1 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++OldCount; });
    auto H1StaleCopy = H1;
    H1.reset();  // 退订,槽位归还

    auto H2 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++NewCount; });  // 可能复用槽位
    H1StaleCopy.reset();  // 旧代数:总线侧被 generation 拦截,不得影响 H2

    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(OldCount, 0u);
    PICTOR_CHECK_EQ(NewCount, 1u);
    PICTOR_CHECK(H2.active());
}

// ---- 超大事件池化 + 非平凡析构(内联与池化两路) ----
PICTOR_TEST_CASE(EventBus_OversizeAndDestructors) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t TagSeen = 0;
    std::byte BlobByte{};

    auto HB = Bus.subscribe<BigEvent>([&](const BigEvent& E) {
        TagSeen = E.Tag;
        BlobByte = E.Blob[0];
    });

    BigEvent Big;
    Big.Tag = 7u;
    Big.Blob[0] = std::byte{0xAB};
    Bus.emitDeferred<BigEvent>(std::move(Big));
    PICTOR_CHECK_EQ(TagSeen, 0u);  // 未 flush
    (void)Bus.flush();
    PICTOR_CHECK_EQ(TagSeen, 7u);
    PICTOR_CHECK_EQ(BlobByte, std::byte{0xAB});
    PICTOR_CHECK_GE(Bus.stats().OversizeAllocated, 1u);

    // 内联非平凡析构:flush 后 Alive 归零
    PICTOR_CHECK_EQ(DtorProbe::Alive, 0);
    Bus.emitDeferred<DtorProbe>(5u);
    PICTOR_CHECK_EQ(DtorProbe::Alive, 1);
    (void)Bus.flush();
    PICTOR_CHECK_EQ(DtorProbe::Alive, 0);

    // 池化非平凡析构
    PICTOR_CHECK_EQ(BigDtorProbe::Alive, 0);
    Bus.emitDeferred<BigDtorProbe>(9u);
    PICTOR_CHECK_EQ(BigDtorProbe::Alive, 1);
    (void)Bus.flush();
    PICTOR_CHECK_EQ(BigDtorProbe::Alive, 0);
    (void)HB;
}

// ---- 多总线隔离:同一事件类型,各总线各持订阅表 ----
PICTOR_TEST_CASE(EventBus_MultiBusIsolation) {
    SingleThreadEventBus BusA(BusConfig{"A"});
    SingleThreadEventBus BusB(BusConfig{"B"});
    uint32_t ACount = 0, BCount = 0;
    auto HA = BusA.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++ACount; });
    auto HB = BusB.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++BCount; });
    (void)HA; (void)HB;  // 句柄须存活至测试结束

    BusA.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(ACount, 1u);
    PICTOR_CHECK_EQ(BCount, 0u);

    BusB.emitDeferred<EPlayerDied>(0u, 0u);
    (void)BusB.flush();
    PICTOR_CHECK_EQ(ACount, 1u);
    PICTOR_CHECK_EQ(BCount, 1u);
}

// ---- 无 RTTI 类型名注册:名字↔稠密索引 ----
PICTOR_TEST_CASE(EventBus_TypeRegistryNames) {
    EventTypeRegistry& Registry = EventTypeRegistry::instance();

    const uint32_t GlobalIdx = EventMetaInfo<PictorEventTestGlobal>::index();
    PICTOR_CHECK_EQ(std::string(Registry.nameOf(GlobalIdx)),
                    std::string("PictorEventTestGlobal"));
    PICTOR_CHECK_EQ(EventMetaInfo<PictorEventTestGlobal>::index(), GlobalIdx);

    const uint32_t PlayerIdx = EventMetaInfo<PictorEventTest::EPlayerDied>::index();
    const uint32_t MouseIdx  = EventMetaInfo<PictorEventTest::EMouseClick>::index();
    PICTOR_CHECK_NE(PlayerIdx, MouseIdx);
    PICTOR_CHECK_NE(PlayerIdx, GlobalIdx);
}

// ---- 句柄拷贝共享同一订阅;最后一副本析构自动退订 ----
PICTOR_TEST_CASE(EventBus_HandleCopyAutoUnsubscribe) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t Count = 0;

    {
        auto H1 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++Count; });
        auto H2 = H1;  // 副本共享同一订阅
        H1.reset();    // 任一 reset 生效
        Bus.emit<EPlayerDied>(0u, 0u);
        PICTOR_CHECK_EQ(Count, 0u);
    }

    {
        auto H3 = Bus.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++Count; });
        Bus.emit<EPlayerDied>(0u, 0u);
        PICTOR_CHECK_EQ(Count, 1u);
    }  // H3 析构:自动退订
    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Count, 1u);
}

// ---- 统计:各通道计数 ----
PICTOR_TEST_CASE(EventBus_StatsCounters) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    auto H = Bus.subscribe<EPlayerDied>([](const EPlayerDied&) {});  // 非捕获 lambda
    (void)H;

    Bus.emit<EPlayerDied>(0u, 0u);
    Bus.emitDeferred<EPlayerDied>(0u, 0u);
    (void)Bus.flush();

    PICTOR_CHECK_EQ(Bus.stats().EmittedImmediate, 1u);
    PICTOR_CHECK_EQ(Bus.stats().EmittedDeferred, 1u);
    PICTOR_CHECK_EQ(Bus.stats().Dispatched, 1u);  // 仅延迟事件走 flush
}

// ---- 一次性订阅:三种回调形态,各触发一次即自动退订 ----
PICTOR_TEST_CASE(EventBus_SubscribeOnce) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t LambdaCount = 0;
    FreeFnCount = 0;

    struct OnceListener {
        uint32_t Count = 0;
        void onDied(const EPlayerDied&) { ++Count; }
    } Listener;

    auto H1 = Bus.subscribeOnce<EPlayerDied>(&onPlayerDiedFree);
    auto H2 = Bus.subscribeOnce<EPlayerDied>(&OnceListener::onDied, &Listener);
    auto H3 = Bus.subscribeOnce<EPlayerDied>([&](const EPlayerDied&) { ++LambdaCount; });

    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(FreeFnCount, 1u);
    PICTOR_CHECK_EQ(Listener.Count, 1u);
    PICTOR_CHECK_EQ(LambdaCount, 1u);

    Bus.emit<EPlayerDied>(0u, 0u);
    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(FreeFnCount, 1u);   // 已自动退订,不再触发
    PICTOR_CHECK_EQ(Listener.Count, 1u);
    PICTOR_CHECK_EQ(LambdaCount, 1u);

    (void)Bus.flush();  // 清扫一次性订阅的墓碑
    PICTOR_CHECK_GE(Bus.stats().SweptNodes, 3u);
    (void)H1; (void)H2; (void)H3;
}

// ---- 前 N 次订阅:subscribeFor 泛化 ----
PICTOR_TEST_CASE(EventBus_SubscribeForNTimes) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t Count = 0;
    auto H = Bus.subscribeFor<EPlayerDied>(3u, [&](const EPlayerDied&) { ++Count; });

    for (uint32_t I = 0; I < 10; ++I) {
        Bus.emit<EPlayerDied>(0u, 0u);
    }
    PICTOR_CHECK_EQ(Count, 3u);
    (void)Bus.flush();
    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Count, 3u);
    (void)H;
}

// ---- 一次性订阅:deferred + flush 路径(墓碑当帧清扫) ----
PICTOR_TEST_CASE(EventBus_SubscribeOnceDeferred) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t Count = 0;
    auto H = Bus.subscribeOnce<EPlayerDied>([&](const EPlayerDied&) { ++Count; });

    Bus.emitDeferred<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Bus.flush(), 1u);   // 首次:触发并打标,flush 末尾清扫
    PICTOR_CHECK_EQ(Count, 1u);

    Bus.emitDeferred<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Bus.flush(), 1u);   // 已退订:数据包仍排空,回调不再触发
    PICTOR_CHECK_EQ(Count, 1u);
    (void)H;
}

// ---- 取消:触发前 reset,永不触发 ----
PICTOR_TEST_CASE(EventBus_SubscribeOnceCancel) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t Count = 0;
    auto H = Bus.subscribeOnce<EPlayerDied>([&](const EPlayerDied&) { ++Count; });
    H.reset();  // 触发前取消

    Bus.emit<EPlayerDied>(0u, 0u);
    Bus.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Count, 0u);
}

// ---- 被 Consumed 截断不算触发:once 订阅保持存活 ----
PICTOR_TEST_CASE(EventBus_SubscribeOnceInterruptible) {
    SingleThreadEventBus Bus(BusConfig{"test"});
    uint32_t OnceCount = 0;
    auto HConsume = Bus.subscribe<EMouseClick>(
        [](const EMouseClick&, bool& Consumed) { Consumed = true; });  // 先订阅:UI 命中
    auto HOnce = Bus.subscribeOnce<EMouseClick>(
        [&](const EMouseClick&, bool&) { ++OnceCount; });              // 后订阅:被截断

    Bus.emit<EMouseClick>(1u);
    PICTOR_CHECK_EQ(OnceCount, 0u);  // 未收到 → 不算触发,仍订阅

    HConsume.reset();                // UI 不再消费
    Bus.emit<EMouseClick>(1u);
    PICTOR_CHECK_EQ(OnceCount, 1u);  // 首次真正收到 → 触发
    Bus.emit<EMouseClick>(1u);
    PICTOR_CHECK_EQ(OnceCount, 1u);  // 已自动退订
    (void)Bus.flush();
    (void)HOnce;
}

// ---- 溢出丢弃(Release 策略;Debug 下断言,故仅 Release 运行) ----
#ifdef NDEBUG
PICTOR_TEST_CASE(EventBus_OverflowDropPolicy) {
    BusConfig Config;
    Config.DeferredCapacity = 16;
    SingleThreadEventBus Bus(std::move(Config));
    auto H = Bus.subscribe<EPlayerDied>([](const EPlayerDied&) {});
    (void)H;

    for (uint32_t I = 0; I < 1000; ++I) {
        Bus.emitDeferred<EPlayerDied>(I, 0u);
    }
    PICTOR_CHECK_GT(Bus.stats().DroppedDeferred, 0u);
    const uint32_t Dispatched = Bus.flush();
    PICTOR_CHECK_EQ(Dispatched, 16u);  // 环内残留全部排空
    PICTOR_CHECK_EQ(Bus.flush(), 0u);
}
#endif

// ---- EventSystem:按名注册 / get-or-create / 注销 / 重建 ----
PICTOR_TEST_CASE(EventSystem_RegisterLookupUnregister) {
    EventSystem& Sys = EventSystem::self();
    constexpr std::string_view Name = "EventSystemTest.Bus1";
    Sys.unregisterSingleThreadEventBus(Name);  // 清理残留(no-op 安全)

    // register 后 get 可见;create 为 get-or-create,返回同一实例
    Sys.registerSingleThreadEventBus(Name);
    auto& Bus1 = Sys.getSingleThreadEventBusByName(Name);
    auto& Bus2 = Sys.createSingleThreadEventBus(Name);
    PICTOR_CHECK_EQ(&Bus1, &Bus2);

    uint32_t Count = 0;
    auto H = Bus1.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++Count; });
    Bus1.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Count, 1u);
    H.reset();  // 契约:句柄必须先于 unregister 析构

    Sys.unregisterSingleThreadEventBus(Name);
    Sys.unregisterSingleThreadEventBus(Name);  // 幂等

    // 重建是全新实例,旧订阅不残留
    auto& Bus3 = Sys.createSingleThreadEventBus(Name);
    uint32_t Count2 = 0;
    auto H2 = Bus3.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++Count2; });
    Bus3.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(Count2, 1u);
    H2.reset();
    Sys.unregisterSingleThreadEventBus(Name);
}

// ---- EventSystem:两类总线各自命名空间互不干扰 ----
PICTOR_TEST_CASE(EventSystem_TwoBusKinds) {
    EventSystem& Sys = EventSystem::self();
    constexpr std::string_view Name = "EventSystemTest.Shared";

    auto& Single = Sys.createSingleThreadEventBus(Name);
    auto& Thread = Sys.createThreadSafeEventBus(Name);  // 同名但不同类,互不干扰

    uint32_t SingleCount = 0, ThreadCount = 0;
    auto HS = Single.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++SingleCount; });
    auto HT = Thread.subscribe<EPlayerDied>([&](const EPlayerDied&) { ++ThreadCount; });

    Single.emit<EPlayerDied>(0u, 0u);
    PICTOR_CHECK_EQ(SingleCount, 1u);
    PICTOR_CHECK_EQ(ThreadCount, 0u);

    std::thread Producer([&Thread] {
        Thread.pushInbox<EPlayerDied>(0u, 0u);
    });
    Producer.join();
    (void)Thread.flush();
    PICTOR_CHECK_EQ(ThreadCount, 1u);

    HS.reset();
    HT.reset();
    Sys.unregisterSingleThreadEventBus(Name);
    Sys.unregisterThreadSafeEventBus(Name);
}

} // namespace
