// EventBus.hpp — 事件总线(受限线程内的调用列表,confined call-list)。
//
// 两种总线(用户选择的双总线架构):
//   SingleThreadEventBus  单线程内部总线:零原子、零锁、无 inbox;
//                         所有入口 Debug 断言"当前线程 == 创建线程",Release 零检查。
//   ThreadSafeEventBus    多线程总线:在单线程总线之上增加 MPMC inbox,
//                         pushInbox<E>() 是唯一可从任意线程调用的入口;
//                         其余入口仍遵守 owner 线程契约(订阅表不做同步)。
//
// 两者同一实现(模板策略),共享已验证的机制:
//   emit<E>(...)         立即同步扇出(函数调用语义,仅 owner 线程)
//   emitDeferred<E>(...) 延迟:写入定长 SPSC 环,不调用任何人(仅 owner 线程)
//   subscribeOnce<E>(...)  一次性订阅:实际被调用一次后自动退订(可 reset 提前取消)
//   subscribeFor<E>(N,...) 前 N 次订阅(subscribeOnce 的泛化,内部同一条路径)
//   pushInbox<E>(...)    跨线程投递(仅 IsThreadSafe;满则按溢出策略丢弃)
//   flush()              唯一释放点(引擎主循环调用):排空 inbox → 排空延迟环至
//                        水位线 → 清扫墓碑;每条事件盖递增 seq。flush 期间新
//                        emitDeferred 的事件排在水位线之后,下一轮 flush 才放出。
//
// 所有权:值语义一条规则 —— 回调收到 const E&,仅在回调内有效,留存须拷贝。
// 扇出顺序 = 订阅顺序(FIFO);可中断事件任一订阅者置 Consumed 即停止后续扇出。
//
// Created by Lzorn on 2026/12/5.

#ifndef PICTOR_EVENT_BUS_HPP
#define PICTOR_EVENT_BUS_HPP

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/containers/MPMCQueue.hpp>
#include <infra/containers/ObjectPool.hpp>
#include <infra/event/Event.hpp>

namespace infra {

// ---- 总线配置 ----
struct BusConfig {
    std::string Name             = "event";
    uint32_t    TypeCapacity     = 128;   // 表头数组初始容量(按需自动增长)
    uint32_t    DeferredCapacity = 4096;  // 延迟环容量(向上取整到 2 的幂,下限 16)

    explicit BusConfig(std::string InName) : Name(std::move(InName)) {}
    BusConfig() = default;
};

// ---- 统计(owner 线程读取;inbox / 池化相关计数为原子,由任意线程写入) ----
struct BusStats {
    uint64_t EmittedImmediate   = 0;
    uint64_t EmittedDeferred    = 0;
    std::atomic<uint64_t> EmittedInbox{0};
    uint64_t Dispatched         = 0;
    uint64_t DroppedDeferred    = 0;
    std::atomic<uint64_t> DroppedInbox{0};
    std::atomic<uint64_t> OversizeAllocated{0};  // 池化分配次数(任意线程 pushInbox 也计入)
    uint64_t SweptNodes         = 0;
};

// ---- inbox 策略:单线程总线用空实现(与真实队列同接口,派发代码零分支) ----
struct NoInbox {
    bool tryPush(EventPacket&) { return false; }
    std::optional<EventPacket> tryPop() { return std::nullopt; }
    template <class OutputIt>
    size_t tryPopBulk(OutputIt, size_t) { return 0; }
};
using RealInbox = MPMCQueue<EventPacket, InboxCapacity>;

// ---- 订阅句柄:RAII、可拷贝(副本共享同一订阅,任一 reset 生效) ----
// 单一类型,两种总线共用:Control 把总线指针与退订操作类型擦除,
// 构造时只存 void* Bus + 退订函数指针(每总线类型一个静态蹦床)。
template <bool ThreadSafe>
class EventBus;

class SubscriptionHandle {
public:
    SubscriptionHandle() = default;
    SubscriptionHandle(void* Bus, void (*UnsubscribeFn)(void*, uint32_t, uint32_t),
                       uint32_t Node, uint32_t Generation);

    // 幂等退订;析构(最后一副本消亡)自动退订。契约:在总线 owner 线程上执行。
    void reset() noexcept;
    ~SubscriptionHandle() = default;  // 共享控制块析构时自动退订

    [[nodiscard]] bool active() const noexcept;

private:
    template <bool ThreadSafe>
    friend class EventBus;

    struct Control {
        void* Bus;
        void (*UnsubscribeFn)(void*, uint32_t, uint32_t);
        uint32_t Node;
        uint32_t Generation;
        bool     Active = true;
        Control(void* InBus, void (*InFn)(void*, uint32_t, uint32_t),
                uint32_t InNode, uint32_t InGen)
            : Bus(InBus), UnsubscribeFn(InFn), Node(InNode), Generation(InGen) {}
        ~Control();  // EventBus 模板完整后定义
    };
    std::shared_ptr<Control> Control_;
};

// ---- 超大事件池:分块平板(槽位地址永不失效,嵌套派发/扩容安全) ----
// 线程模型: FreeHead 是无锁 CAS 空闲链(任意线程压/弹); 块表(Chunks)与扩容
// 由 Mutex 互斥 —— 块对象一经创建地址永不变(vector 重分配只移动 unique_ptr
// 数组, 不移动块本身), 因此定位块之后, 槽位首 4 字节的链指针可在锁外无锁
// 读写(先写链指针、再 CAS 发布槽号, release/acquire 配对)。
class OversizePool {
    static constexpr uint32_t SlotsPerChunk = 8;
    struct alignas(16) Chunk {
        std::byte Data[SlotsPerChunk * MaxPayloadSize];
    };

public:
    // 取槽(任意线程): 无锁 CAS 弹栈; 空栈时加锁扩容(冷路径)
    uint32_t alloc() {
        for (;;) {
            uint32_t Head = FreeHead.load(std::memory_order_acquire);
            if (Head == EmptyNodeIndex) {
                std::lock_guard Lock(Mutex);
                // 双检: 并发弹空后他线程可能刚扩容完
                if (FreeHead.load(std::memory_order_relaxed) == EmptyNodeIndex) {
                    Chunks.push_back(std::make_unique<Chunk>());
                    const uint32_t Base =
                        static_cast<uint32_t>((Chunks.size() - 1) * SlotsPerChunk);
                    Chunk* const NewChunk = Chunks.back().get();
                    // 新块槽 1..N-1 以与 free 相同的 CAS 协议压栈(锁内直接用裸块指针)
                    for (uint32_t I = 1; I < SlotsPerChunk; ++I) {
                        pushSlotRaw(NewChunk, I, Base + I);
                    }
                    return Base;  // 新块槽 0 直接取走
                }
                continue;  // 重新弹栈
            }
            Chunk* const C = chunkOf(Head);
            const uint32_t Next = linkOf(C, Head % SlotsPerChunk);
            if (FreeHead.compare_exchange_weak(Head, Next, std::memory_order_acq_rel,
                                               std::memory_order_acquire)) {
                return Head;
            }
        }
    }

    // 归还槽(任意线程): 无锁 CAS 压栈
    void free(uint32_t Slot) noexcept {
        pushSlotRaw(chunkOf(Slot), Slot % SlotsPerChunk, Slot);
    }

    // 槽位 → 负载地址(任意线程; 槽位在占用期内地址稳定)
    [[nodiscard]] void* data(uint32_t Slot) const {
        return chunkOf(Slot)->Data + (Slot % SlotsPerChunk) * MaxPayloadSize;
    }

private:
    // 定位槽位所属块(与扩容互斥; 返回的块指针长期有效)
    [[nodiscard]] Chunk* chunkOf(uint32_t Slot) const {
        std::lock_guard Lock(Mutex);
        return Chunks[Slot / SlotsPerChunk].get();
    }

    static void setLink(Chunk* C, uint32_t SlotInChunk, uint32_t Next) noexcept {
        std::memcpy(C->Data + SlotInChunk * MaxPayloadSize, &Next, sizeof(Next));
    }
    [[nodiscard]] static uint32_t linkOf(Chunk* C, uint32_t SlotInChunk) noexcept {
        uint32_t Next = 0;
        std::memcpy(&Next, C->Data + SlotInChunk * MaxPayloadSize, sizeof(Next));
        return Next;
    }
    // 空闲链压栈: 先写链指针、再 CAS 发布槽号(release), 弹栈侧 acquire 配对
    void pushSlotRaw(Chunk* C, uint32_t SlotInChunk, uint32_t Slot) noexcept {
        for (;;) {
            uint32_t Head = FreeHead.load(std::memory_order_relaxed);
            setLink(C, SlotInChunk, Head);
            if (FreeHead.compare_exchange_weak(Head, Slot, std::memory_order_release,
                                               std::memory_order_relaxed)) {
                return;
            }
        }
    }

    std::vector<std::unique_ptr<Chunk>> Chunks;
    std::atomic<uint32_t> FreeHead{EmptyNodeIndex};
    mutable std::mutex Mutex;   // 保护 Chunks 块表与扩容(冷路径)
};

// ---- 延迟环:定长 SPSC,owner 线程独占,零原子;水位线防重入 ----
// Head/Tail/Watermark 为单调递增计数器(索引时才 & Mask):若计数也回绕,
// (Tail - Head) == Capacity 的判满在回绕后失效,环满会被静默覆盖。
struct DeferredRing {
    void init(uint32_t CapacityPow2) {
        Capacity = CapacityPow2;
        Mask     = Capacity - 1;
        Buf      = std::make_unique<EventPacket[]>(Capacity);
    }
    [[nodiscard]] bool full() const noexcept { return (Tail - Head) == Capacity; }
    [[nodiscard]] EventPacket& slot(uint32_t Index) noexcept { return Buf[Index & Mask]; }

    std::unique_ptr<EventPacket[]> Buf;
    uint32_t Capacity  = 0;
    uint32_t Mask      = 0;
    uint32_t Head      = 0;
    uint32_t Tail      = 0;
    uint32_t Watermark = 0;
};

[[nodiscard]] inline uint32_t nextPow2(uint32_t Value) noexcept {
    if (Value <= 16) {
        return 16;
    }
    --Value;
    Value |= Value >> 1;
    Value |= Value >> 2;
    Value |= Value >> 4;
    Value |= Value >> 8;
    Value |= Value >> 16;
    return Value + 1;
}

// ============================================================================
// EventBus<IsThreadSafe>
// ============================================================================
template <bool IsThreadSafe>
class EventBus {
    // ---- 编译期辅助:requires 子句不参与完整类上下文,必须先声明 ----
    template <class E, class... A>
    static constexpr bool MemberSignatureOk =
        (std::is_same_v<std::tuple<A...>, std::tuple<const E&>>) ||
        (interruptible_event<E> &&
         std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>);

    template <class E, class Callable>
    static constexpr bool CallableMatches =
        interruptible_event<E>
            ? std::is_invocable_v<Callable&, const E&, bool&>
            : std::is_invocable_v<Callable&, const E&>;

    template <class E, class Callable>
    struct Thunk {
        Callable Cb;
    };

    // 类型擦除蹦床:句柄侧只存 void* + 函数指针,与总线模板类型解耦。
    // 必须先于 subscribeImpl 声明(否则 &EventBus::xxx<...> 的 < 会被误解析)。
    static void unsubscribeTrampoline(void* Bus, uint32_t Node, uint32_t Generation) {
        static_cast<EventBus*>(Bus)->unsubscribe(Node, Generation);
    }

public:
    // ---- 创建:运行时绑定创建线程 id(线程契约自此生效) ----
    explicit EventBus(BusConfig Config = {})
        : OwnerThreadId(std::this_thread::get_id()),
          Name(std::move(Config.Name)) {
        Types.reserve(Config.TypeCapacity);
        Deferred.init(nextPow2(Config.DeferredCapacity));
    }

    EventBus(const EventBus&)            = delete;
    EventBus& operator=(const EventBus&) = delete;
    EventBus(EventBus&&)                 = delete;
    EventBus& operator=(EventBus&&)      = delete;

    ~EventBus() {
        // 契约:全部 SubscriptionHandle 必须先于总线析构。
        // 残留的延迟/inbox 事件在此清理负载(池化负载归还,非平凡析构被调用)。
        while (Deferred.Head != Deferred.Tail) {
            release(Deferred.slot(Deferred.Head++));
        }
        while (auto Popped = InboxStore.tryPop()) {
            release(*Popped);
        }
    }

    // ---- 订阅(owner 线程,冷路径;扇出顺序 = 订阅顺序) ----
    template <event E> requires (!interruptible_event<E>)
    [[nodiscard]] SubscriptionHandle subscribe(void (*Fn)(const E&)) {
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr);
    }

    template <event E> requires interruptible_event<E>
    [[nodiscard]] SubscriptionHandle subscribe(void (*Fn)(const E&, bool&)) {
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr);
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribe(R (C::*Pm)(A...), C* Obj) {
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                0, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                0, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribe(R (C::*Pm)(A...) const, const C* Obj) {
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                0, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                0, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    // 捕获 lambda / 仿函数(订阅时分配一次 thunk,冷路径)
    template <event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && CallableMatches<E, Callable>)
    [[nodiscard]] SubscriptionHandle subscribe(Callable&& Cb) {
        return subscribeCallable<E>(0, std::forward<Callable>(Cb));
    }

    // ---- 一次性订阅:触发一次后自动退订(内部 = subscribeFor 的 N=1) ----
    // 语义:实际被调用才计数;被可中断事件前面的订阅者 Consumed 截断不算触发。
    template <event E> requires (!interruptible_event<E>)
    [[nodiscard]] SubscriptionHandle subscribeOnce(void (*Fn)(const E&)) {
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr, 1);
    }

    template <event E> requires interruptible_event<E>
    [[nodiscard]] SubscriptionHandle subscribeOnce(void (*Fn)(const E&, bool&)) {
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr, 1);
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribeOnce(R (C::*Pm)(A...), C* Obj) {
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                1, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                1, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribeOnce(R (C::*Pm)(A...) const, const C* Obj) {
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                1, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                1, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    template <event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && CallableMatches<E, Callable>)
    [[nodiscard]] SubscriptionHandle subscribeOnce(Callable&& Cb) {
        return subscribeCallable<E>(1, std::forward<Callable>(Cb));
    }

    // ---- 前 N 次订阅(subscribeOnce 的泛化;Times ≥ 1,Debug 断言) ----
    template <event E> requires (!interruptible_event<E>)
    [[nodiscard]] SubscriptionHandle subscribeFor(uint32_t Times, void (*Fn)(const E&)) {
        assert(Times >= 1 && "EventBus::subscribeFor: Times 必须 ≥ 1");
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr, Times);
    }

    template <event E> requires interruptible_event<E>
    [[nodiscard]] SubscriptionHandle subscribeFor(uint32_t Times, void (*Fn)(const E&, bool&)) {
        assert(Times >= 1 && "EventBus::subscribeFor: Times 必须 ≥ 1");
        return subscribeImpl<E>(&EventBus::invokeFree<E>, userdataOf(Fn), nullptr, Times);
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribeFor(uint32_t Times, R (C::*Pm)(A...), C* Obj) {
        assert(Times >= 1 && "EventBus::subscribeFor: Times 必须 ≥ 1");
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                Times, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                Times, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    template <event E, class C, class R, class... A>
        requires MemberSignatureOk<E, A...>
    [[nodiscard]] SubscriptionHandle subscribeFor(uint32_t Times, R (C::*Pm)(A...) const, const C* Obj) {
        assert(Times >= 1 && "EventBus::subscribeFor: Times 必须 ≥ 1");
        if constexpr (interruptible_event<E>) {
            return subscribeCallable<E>(
                Times, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
        } else {
            return subscribeCallable<E>(
                Times, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
        }
    }

    template <event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && CallableMatches<E, Callable>)
    [[nodiscard]] SubscriptionHandle subscribeFor(uint32_t Times, Callable&& Cb) {
        assert(Times >= 1 && "EventBus::subscribeFor: Times 必须 ≥ 1");
        return subscribeCallable<E>(Times, std::forward<Callable>(Cb));
    }

    // ---- 发射(owner 线程,热路径) ----
    template <event E, class... A>
    void emit(A&&... Args) {
        checkThread();
        const uint32_t Idx = EventMetaInfo<E>::index();
        ensureTypeCapacity(Idx);  // 可预测分支,~亚纳秒;换取"未订阅先发射"不再是 UB
        if (Types[Idx].Head == EmptyNodeIndex) {
            return;  // 无订阅者:零成本返回
        }
        EventPacket Pkt;
        constructPayload<E>(Pkt, Idx, std::forward<A>(Args)...);
        ++Stats.EmittedImmediate;
        DispatchScope Scope(DispatchDepth);  // RAII: 回调异常同样回退深度
        dispatchNow(Pkt);
    }

    template <event E, class... A>
    void emitDeferred(A&&... Args) {
        checkThread();
        const uint32_t Idx = EventMetaInfo<E>::index();
        ensureTypeCapacity(Idx);
        if (Deferred.full()) {
            onOverflow<E>(false);
            return;
        }
        // constructPayload 会先析构槽内残留(flush 移出后遗留的已移动内联对象),
        // 再原位构造新负载 —— 满环回调内重入 emitDeferred 亦不会覆盖正在派发
        // 的事件(该事件已被 flush 移出环, 驻留在派发栈上)。
        EventPacket& Slot = Deferred.slot(Deferred.Tail);
        constructPayload<E>(Slot, Idx, std::forward<A>(Args)...);
        ++Deferred.Tail;  // 单调计数,索引时 & Mask;u32 回绕按 2^32 计
        ++Stats.EmittedDeferred;
    }

    // ---- 跨线程投递:唯一线程安全入口(仅 ThreadSafeEventBus,任意线程) ----
    template <event E, class... A>
        requires (IsThreadSafe)
    void pushInbox(A&&... Args) {
        const uint32_t Idx = EventMetaInfo<E>::index();
        EventPacket Pkt;
        constructPayload<E>(Pkt, Idx, std::forward<A>(Args)...);
        if (InboxStore.tryPush(Pkt)) {  // 入队成功才移动转移所有权;失败时 Pkt 完好
            Stats.EmittedInbox.fetch_add(1, std::memory_order_relaxed);
        } else {
            release(Pkt);  // 丢弃:归还负载(队列已满)
            onOverflow<E>(true);
        }
    }

    // ---- flush:唯一释放点(owner 线程,引擎主循环调用) ----
    // 顺序契约:inbox(跨线程)先于延迟环(本线程),各自 FIFO;seq 单调递增。
    [[nodiscard]] uint32_t flush() {
        checkThread();
        assert(DispatchDepth == 0 && "EventBus::flush: 不应在派发回调中调用");
        Deferred.Watermark = Deferred.Tail;
        uint32_t Dispatched = 0;

        DispatchScope Scope(DispatchDepth);  // 排空期间退订走墓碑路径,末尾统一清扫
        EventPacket Batch[64];
        try {
            for (size_t Count = InboxStore.tryPopBulk(Batch, 64); Count > 0;
                 Count = InboxStore.tryPopBulk(Batch, 64)) {
                for (size_t I = 0; I < Count; ++I) {
                    Batch[I].Seq = ++Seq;
                    dispatchNow(Batch[I]);
                    ++Dispatched;
                }
            }
            while (Deferred.Head != Deferred.Watermark) {
                // 先把事件包整体移出环再派发: 回调内重入 emitDeferred 复用同槽
                // 也不会覆盖正在派发的负载(负载已在本函数栈上); 移出后槽内仅剩
                // 可析构残留(内联)或空槽(池化), 下次写入前由 constructPayload 清理。
                EventPacket Pkt = std::move(Deferred.slot(Deferred.Head++));
                Pkt.Seq = ++Seq;
                dispatchNow(Pkt);
                ++Dispatched;
            }
        } catch (...) {
            // 回调抛出: 当前批次中尚未派发的包统一归还(已释放的包钩子已清空,
            // 重复释放为安全空操作); 延迟环中未取出的槽不受影响, 下一轮继续。
            for (EventPacket& P : Batch) {
                release(P);
            }
            throw;
        }

        sweepTombstones();
        Stats.Dispatched += Dispatched;
        return Dispatched;
    }

    // 内部接口:句柄复位/析构时调用(请勿绕过句柄直接调用)。
    void unsubscribe(uint32_t Node, uint32_t Generation) {
        checkThread();
        if (Node >= Generations.size() || Generations[Node] != Generation) {
            return;  // 已退订 / 槽位已被回收复用(防 ABA)
        }
        auto It = NodePool.getIterator(Node);
        if (DispatchDepth > 0) {
            It->IsTombstone = true;  // 派发中:只打标
            return;
        }
        unlinkAndFree(Node, *It);  // 快路径:立即摘除回收
    }

    [[nodiscard]] const BusStats& stats() const noexcept { return Stats; }
    [[nodiscard]] const std::string& name() const noexcept { return Name; }

private:
    // 派发深度守卫: 回调异常等所有退出路径统一回退(替代手工 ++/-- 的泄漏窗口)
    class DispatchScope {
    public:
        explicit DispatchScope(uint32_t& Depth) noexcept : DepthRef(Depth) { ++DepthRef; }
        ~DispatchScope() noexcept { --DepthRef; }
        DispatchScope(const DispatchScope&)            = delete;
        DispatchScope& operator=(const DispatchScope&) = delete;

    private:
        uint32_t& DepthRef;
    };

    void checkThread() const {
#ifndef NDEBUG
        assert(OwnerThreadId == std::this_thread::get_id() &&
               "EventBus: 违反总线线程契约(非 owner 线程访问)");
#endif
    }

    void ensureTypeCapacity(uint32_t Idx) {
        while (Types.size() <= Idx) {
            Types.emplace_back();
        }
    }

    template <class FnPtr>
    static void* userdataOf(FnPtr Fn) noexcept {
        static_assert(sizeof(FnPtr) <= sizeof(void*), "函数指针应不大于 void*");
        void* Out = nullptr;
        std::memcpy(&Out, &Fn, sizeof(Fn));
        return Out;
    }

    // ---- 编译期生成的桥:类型擦除只在订阅时发生,派发只做一次间接调用 ----
    template <class E>
    static void invokeFree(EventPacket& Pkt, void* Userdata) {
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        if constexpr (interruptible_event<E>) {
            void (*Fn)(const E&, bool&) = nullptr;
            std::memcpy(&Fn, &Userdata, sizeof(Fn));
            bool Consumed = false;
            Fn(Ev, Consumed);
            if (Consumed) {
                Pkt.Flags |= ConsumedFlag;
            }
        } else {
            void (*Fn)(const E&) = nullptr;
            std::memcpy(&Fn, &Userdata, sizeof(Fn));
            Fn(Ev);
        }
    }

    template <class E, class Callable>
    static void invokeThunk(EventPacket& Pkt, void* Userdata) {
        auto* Self = static_cast<Thunk<E, Callable>*>(Userdata);
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        if constexpr (interruptible_event<E>) {
            bool Consumed = false;
            Self->Cb(Ev, Consumed);
            if (Consumed) {
                Pkt.Flags |= ConsumedFlag;
            }
        } else {
            Self->Cb(Ev);
        }
    }

    template <class E, class Callable>
    static void deleteThunk(void* Userdata) {
        delete static_cast<Thunk<E, Callable>*>(Userdata);
    }

    // ---- 订阅核心 ----
    template <event E>
    SubscriptionHandle subscribeImpl(void (*Fn)(EventPacket&, void*),
                                     void* Userdata, void (*DeleteUser)(void*),
                                     uint32_t TimesLimit = 0) {
        checkThread();
        const uint32_t Idx = EventMetaInfo<E>::index();
        ensureTypeCapacity(Idx);
        SubscriptNode Node;           // 冷路径:构造后 append 入池
        Node.Next           = EmptyNodeIndex;
        Node.Prev           = EmptyNodeIndex;
        Node.TypeIndex      = Idx;
        Node.Fn             = Fn;
        Node.Userdata       = Userdata;
        Node.DeleteUser     = DeleteUser;
        Node.TimesRemaining = TimesLimit;  // 0 = 无限;1 = once;N = 前 N 次
        Node.IsTombstone    = false;
        auto It = NodePool.append(std::move(Node));  // 返回迭代器
        const uint32_t Slot = static_cast<uint32_t>(NodePool.getSlotIndex(It));
        if (Generations.size() <= Slot) {
            Generations.resize(Slot + 1, 0);
        }
        appendToList(Types[Idx], Slot);
        return SubscriptionHandle(this, &EventBus::unsubscribeTrampoline,
                                  Slot, Generations[Slot]);
    }

    template <event E, class Callable>
    SubscriptionHandle subscribeCallable(uint32_t TimesLimit, Callable&& Cb) {
        using Decayed = std::decay_t<Callable>;
        auto* ThunkPtr = new Thunk<E, Decayed>{std::forward<Callable>(Cb)};
        return subscribeImpl<E>(&EventBus::invokeThunk<E, Decayed>, ThunkPtr,
                                &EventBus::deleteThunk<E, Decayed>, TimesLimit);
    }

    void appendToList(TypeSlot& Slot, uint32_t Node) {
        if (Slot.Tail == EmptyNodeIndex) {
            Slot.Head = Slot.Tail = Node;
            return;
        }
        NodePool.getIterator(Slot.Tail)->Next = Node;
        NodePool.getIterator(Node)->Prev = Slot.Tail;
        Slot.Tail = Node;
    }

    void unlinkAndFree(uint32_t Node, SubscriptNode& NodeRef) {
        TypeSlot& Slot = Types[NodeRef.TypeIndex];
        if (NodeRef.Prev != EmptyNodeIndex) {
            NodePool.getIterator(NodeRef.Prev)->Next = NodeRef.Next;
        } else {
            Slot.Head = NodeRef.Next;
        }
        if (NodeRef.Next != EmptyNodeIndex) {
            NodePool.getIterator(NodeRef.Next)->Prev = NodeRef.Prev;
        } else {
            Slot.Tail = NodeRef.Prev;
        }
        if (NodeRef.DeleteUser) {
            NodeRef.DeleteUser(NodeRef.Userdata);
        }
        ++Generations[Node];
        NodePool.erase(NodePool.getIterator(Node));
        ++Stats.SweptNodes;
    }

    void sweepTombstones() {
        for (TypeSlot& Slot : Types) {
            if (Slot.Head == EmptyNodeIndex) {
                continue;
            }
            uint32_t Node = Slot.Head;
            while (Node != EmptyNodeIndex) {
                auto It = NodePool.getIterator(Node);
                const uint32_t Next = It->Next;
                if (It->IsTombstone) {
                    unlinkAndFree(Node, *It);
                }
                Node = Next;
            }
        }
    }

    // ---- 负载构造 / 归还 ----
    template <event E, class... A>
    void constructPayload(EventPacket& Pkt, uint32_t Idx, A&&... Args) {
        // 槽位复用(延迟环移出后的残留 / 复用包): 先析构残留负载; 池化残留
        // (防御性: 正常移动已转移所有权, 不应出现)归还槽位。
        const bool WasPooled = (Pkt.Flags & PooledFlag) != 0;
        const uint32_t Slot  = WasPooled ? Pkt.pooledSlot() : 0;
        Pkt.destroySelf();  // 析构负载并清空生命周期钩子
        if (WasPooled) {
            Oversize.free(Slot);
        }

        Pkt.TypeIndex   = Idx;
        Pkt.PayloadSize = static_cast<uint16_t>(sizeof(E));
        Pkt.Seq         = 0;
        void* Where = Pkt.InlineStorage;
        if constexpr (sizeof(E) > InlineSize) {
            const uint32_t NewSlot = Oversize.alloc();
            Stats.OversizeAllocated.fetch_add(1, std::memory_order_relaxed);
            Where = Oversize.data(NewSlot);
            Pkt.Flags |= PooledFlag;
            Pkt.setPooled(Where, NewSlot);
        }
        // 事件构造可能抛出(用户类型构造失败): 池化路径须归还已取出的槽位,
        // 否则每次构造失败泄漏一个槽(池只有固定 chunk, 反复失败会耗尽)。
        // PICTOR_TRY 兼容无异常构建(此时 construct_at 不可能抛出, catch 体为死代码).
        PICTOR_TRY {
            std::construct_at(reinterpret_cast<E*>(Where), std::forward<A>(Args)...);
        }
        PICTOR_CATCH_ALL {
            if constexpr (sizeof(E) > InlineSize) {
                Stats.OversizeAllocated.fetch_sub(1, std::memory_order_relaxed);
                Oversize.free(Pkt.pooledSlot());
                Pkt.Flags &= ~PooledFlag;   // 清池化标记: 避免后续 release 双归还
            }
            PICTOR_RETHROW;
        }
        // 捕获类型擦除生命周期钩子: 此后移动 / 析构 / 归还全程不查注册表
        // (派发路径零注册表访问; 平凡类型钩子为 nullptr, 零开销)。放在构造
        // 之后: 事件构造抛出时钩子仍为空, 包析构不触碰未构造对象。
        if constexpr (!std::is_trivially_destructible_v<E>) {
            Pkt.Dtor = &destroyPayload<E>;
        }
        if constexpr (!std::is_trivially_copyable_v<E>) {
            Pkt.MoveCtor = &moveConstructPayload<E>;
        }
    }

    // 归还负载: 析构 + 池化槽位回池 + 清空生命周期钩子(复用/析构安全)。
    // 任意线程可调用(pushInbox 溢出丢弃路径在生产者线程执行)。
    void release(EventPacket& Pkt) {
        const bool WasPooled = (Pkt.Flags & PooledFlag) != 0;
        const uint32_t Slot  = WasPooled ? Pkt.pooledSlot() : 0;
        Pkt.destroySelf();
        if (WasPooled) {
            Oversize.free(Slot);
        }
    }

    // ---- 扇出:单次间接调用,零分配、零锁、零注册表访问 ----
    void dispatchNow(EventPacket& Pkt) {
        ensureTypeCapacity(Pkt.TypeIndex);  // 可预测分支;兜底跨线程 inbox 的新类型
        try {
            uint32_t Node = Types[Pkt.TypeIndex].Head;
            while (Node != EmptyNodeIndex) {
                auto It = NodePool.getIterator(Node);
                const uint32_t Next = It->Next;
                if (!It->IsTombstone) {
                    // 限次订阅: 先扣减/打墓碑、再调用回调 —— 回调内重入同类型
                    // 事件不再命中本节点(subscribeOnce 恰被调用一次); 本节点即将
                    // 被调用, 计数语义与"实际被调用才计数"一致(被 Consumed 截断
                    // 的后继节点根本不会走到这里)。
                    const uint32_t Remaining = It->TimesRemaining;
                    if (Remaining != 0) {
                        if (Remaining == 1) {
                            It->IsTombstone = true;  // 派发中: 打标, flush 末尾清扫
                        } else {
                            It->TimesRemaining = Remaining - 1;
                        }
                    }
                    It->Fn(Pkt, It->Userdata);
                    if (Pkt.Flags & ConsumedFlag) {
                        break;  // 可中断事件: 已被消费, 停止扇出
                    }
                }
                Node = Next;
            }
        } catch (...) {
            release(Pkt);  // 回调抛出: 先归还负载再重抛, 不泄漏、不破坏后续 flush
            throw;
        }
        release(Pkt);  // 负载析构 + 池化槽位归还(平凡类型为 no-op)
    }

    template <event E>
    void onOverflow(bool FromInbox) {
        if (FromInbox) {
            Stats.DroppedInbox.fetch_add(1, std::memory_order_relaxed);
        } else {
            ++Stats.DroppedDeferred;
        }
        if (!OverflowLogged.exchange(true, std::memory_order_relaxed)) {
            std::fprintf(stderr,
                         "[EventBus] 队列溢出: 事件 %s 被丢弃(后续丢弃仅计数)\n",
                         EventTypeRegistry::instance()
                             .nameOf(EventMetaInfo<E>::index())
                             .c_str());
        }
        assert(false && "EventBus 队列溢出(Debug 策略: 断言; Release 策略: 丢弃+计数)");
    }

    // ---- 成员 ----
    std::thread::id OwnerThreadId;   // 创建时运行时捕获
    std::string Name;

    std::vector<TypeSlot> Types;        // 表头数组:按稠密事件索引寻址
    std::vector<uint32_t> Generations;  // 每槽位代数:防令牌 ABA(外部数组,槽位复用不重置)
    ObjectPool<SubscriptNode> NodePool;
    DeferredRing Deferred;
    [[no_unique_address]] std::conditional_t<IsThreadSafe, RealInbox, NoInbox> InboxStore;
    OversizePool Oversize;

    BusStats Stats;
    uint32_t DispatchDepth = 0;
    uint64_t Seq = 0;
    std::atomic<bool> OverflowLogged{false};
};

// ---- 两种总线的公开类型 ----
using SingleThreadEventBus = EventBus<false>;
using ThreadSafeEventBus   = EventBus<true>;

// ---- SubscriptionHandle:在 EventBus 模板完整后实现 ----
// 注意:必须把参数直接传给 make_shared 原地构造,不能先造临时 Control ——
// 临时 Control 的析构会触发自动退订,把刚建立的订阅撤销掉。
inline SubscriptionHandle::SubscriptionHandle(void* Bus,
                                              void (*UnsubscribeFn)(void*, uint32_t, uint32_t),
                                              uint32_t Node, uint32_t Generation)
    : Control_(std::make_shared<Control>(Bus, UnsubscribeFn, Node, Generation)) {
}

inline void SubscriptionHandle::reset() noexcept {
    if (Control_ && Control_->Active && Control_->Bus) {
        Control_->UnsubscribeFn(Control_->Bus, Control_->Node, Control_->Generation);
        Control_->Active = false;
    }
    Control_.reset();
}

inline bool SubscriptionHandle::active() const noexcept {
    return Control_ && Control_->Active;
}

inline SubscriptionHandle::Control::~Control() {
    if (Active && Bus) {
        UnsubscribeFn(Bus, Node, Generation);
    }
}

} // namespace infra

#endif // PICTOR_EVENT_BUS_HPP
