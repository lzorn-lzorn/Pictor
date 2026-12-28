// EventBus.hpp(内部实现)— 总线核心: 槽位 / 角色表 / 事件池 / 派发 / 延迟环 / inbox。
//
// 本文件不属于公共 API:公共入口是 EventHub.hpp 的能力句柄(BusOwner / BusView /
// PublishHandle / SubscriptionHandle),总线实现位于 infra::eventbus 内部命名空间。
// 本头在 EventHub.hpp 末尾被包含, 以提供句柄模板成员的定义(句柄声明在前,
// 总线完整定义在后, 无循环依赖)。
//
// 核心机制(自既有实现迁移, 语义不变):
//   emit       立即同步扇出(函数调用语义,仅 owner 线程;要求发布资格)
//   emitDeferred 写入定长 SPSC 环,不调用任何人(仅 owner 线程)
//   pushInbox  跨线程投递(仅 ThreadSafe 总线;满则按溢出策略丢弃)
//   flush      唯一释放点:inbox → 延迟环至水位线 → 清扫墓碑;seq 递增
//   subscribe  订阅即注册监听资格;扇出顺序 = 挂接顺序(FIFO);
//              可中断事件消费权随发布资格(纯监听者恒 const E&)
//   所有权     回调收到 const E&,仅回调内有效,留存须拷贝
//
// 内存: 全部容器/块经 infra 分配器管线(EngineAllocator / AllocatorFacade)。
// 日志: 溢出/授权经 runtime::Logger(LogEventBus 类别)。
//
// Created by Lzorn on 2026/12/28.

#ifndef PICTOR_EVENTBUS_IMPL_HPP
#define PICTOR_EVENTBUS_IMPL_HPP

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <infra/common/Exception.hpp>
#include <infra/containers/MPMCQueue.hpp>
#include <infra/containers/ObjectPool.hpp>
#include <infra/eventbus/EventHub.hpp>
#include <infra/memory/MemoryAllocator.hpp>

namespace infra::eventbus {

// ---- 订阅节点(驻留 ObjectPool;链表链接用池下标,重分配零失效) ----
// 注:代数(防令牌 ABA)不放在节点内 —— 槽位被 ObjectPool 复用重建时字段会重置,
//     必须由总线侧并行维护 Generations 数组。
struct SubscriptNode {
    uint32_t Next      = EmptyNodeIndex;
    uint32_t Prev      = EmptyNodeIndex;
    uint32_t TypeIndex = 0;
    ModuleId Owner{};                                 // 挂接回调的模块
    EEventRole RoleAtAttach = EEventRole::None;       // 挂接时资格:决定回调形态与消费权
    void (*Fn)(EventPacket&, void*) = nullptr;        // 派发热路径:一次间接调用
    void* Userdata    = nullptr;
    void (*DeleteUser)(void*) = nullptr;              // thunk 用户数据析构(自由函数为 nullptr)
    uint32_t TimesRemaining = 0;                      // 限次订阅剩余次数(0 = 无限;
                                                      // subscribeOnce = 1,subscribeFor = N)
    bool   IsTombstone = false;                       // 派发中退订:只打标,flush 末尾清扫
};

struct TypeSlot {
    uint32_t Head = EmptyNodeIndex;
    uint32_t Tail = EmptyNodeIndex;
};

// ---- 角色表:模块稠密索引的排序小集合(冷路径:排序插入 + 二分查找) ----
class RoleSet {
public:
    [[nodiscard]] bool contains(uint32_t ModuleIndex) const noexcept {
        return std::binary_search(Indices.begin(), Indices.end(), ModuleIndex);
    }
    // 插入;已存在返回 false(幂等)。
    bool add(uint32_t ModuleIndex) {
        auto const Pos = std::lower_bound(Indices.begin(), Indices.end(), ModuleIndex);
        if (Pos != Indices.end() && *Pos == ModuleIndex) {
            return false;
        }
        Indices.insert(Pos, ModuleIndex);
        return true;
    }
    // 移除;不存在返回 false。
    bool remove(uint32_t ModuleIndex) noexcept {
        auto const Pos = std::lower_bound(Indices.begin(), Indices.end(), ModuleIndex);
        if (Pos == Indices.end() || *Pos != ModuleIndex) {
            return false;
        }
        Indices.erase(Pos);
        return true;
    }
    [[nodiscard]] size_t size() const noexcept { return Indices.size(); }
    [[nodiscard]] bool empty() const noexcept { return Indices.empty(); }
    [[nodiscard]] uint32_t const* data() const noexcept { return Indices.data(); }

private:
    std::vector<uint32_t, EngineAllocator<uint32_t>> Indices;
};

// ---- 经 infra 分配器管线构造/析构的 unique_ptr 辅助 ----
template <class T>
struct AllocatedDeleter {
    void operator()(T* Ptr) const noexcept {
        if (Ptr == nullptr) {
            return;
        }
        std::destroy_at(Ptr);
        AllocatorFacade::deallocate(Ptr, sizeof(T), alignof(T));
    }
};

template <class T, class... ArgTypes>
std::unique_ptr<T, AllocatedDeleter<T>> makeAllocated(ArgTypes&&... Arguments) {
    void* Raw = AllocatorFacade::allocate(sizeof(T), alignof(T));
    PICTOR_TRY {
        return std::unique_ptr<T, AllocatedDeleter<T>>(
            std::construct_at(static_cast<T*>(Raw), std::forward<ArgTypes>(Arguments)...));
    }
    PICTOR_CATCH_ALL {
        AllocatorFacade::deallocate(Raw, sizeof(T), alignof(T));
        PICTOR_RETHROW;
    }
}

// ---- 超大事件池:分块平板(槽位地址永不失效,嵌套派发/扩容安全) ----
// 线程模型: FreeHead 是无锁 CAS 空闲链(任意线程压/弹); 块表(Chunks)与扩容
// 由 Mutex 互斥 —— 块对象一经创建地址永不变(vector 重分配只移动 unique_ptr
// 数组, 不移动块本身), 因此定位块之后, 槽位首 4 字节的链指针可在锁外无锁
// 读写(先写链指针、再 CAS 发布槽号, release/acquire 配对)。
// 内存: 块经 AllocatorFacade(Persistent 生命周期提示, 长驻块), 块表经
// EngineAllocator;Allocated 为在用槽位计数(内省用)。
class OversizePool {
    static constexpr uint32_t SlotsPerChunk = 8;
    struct alignas(16) Chunk {
        std::byte Data[SlotsPerChunk * MaxPayloadSize];
    };
    struct ChunkDeleter {
        void operator()(Chunk* Ptr) const noexcept {
            if (Ptr == nullptr) {
                return;
            }
            AllocatorFacade::deallocate(Ptr, sizeof(Chunk), alignof(Chunk));
        }
    };

public:
    // 预分配 InitialChunks 个块(声明事件时调用;冷路径)。
    void init(uint32_t InitialChunks) {
        if (InitialChunks == 0) {
            return;
        }
        std::lock_guard Lock(Mutex);
        for (uint32_t I = 0; I < InitialChunks; ++I) {
            uint32_t const Base = growChunkLocked();
            pushSlotRaw(Chunks.back().get(), 0, Base);   // 预分配块槽 0 同样入栈
        }
    }

    [[nodiscard]] uint32_t allocated() const noexcept {
        return Allocated.load(std::memory_order_relaxed);
    }

    // 取槽(任意线程): 无锁 CAS 弹栈; 空栈时加锁扩容(冷路径)
    uint32_t alloc() {
        for (;;) {
            uint32_t Head = FreeHead.load(std::memory_order_acquire);
            if (Head == EmptyNodeIndex) {
                std::lock_guard Lock(Mutex);
                // 双检: 并发弹空后他线程可能刚扩容完
                if (FreeHead.load(std::memory_order_relaxed) == EmptyNodeIndex) {
                    Allocated.fetch_add(1, std::memory_order_relaxed);
                    return growChunkLocked();   // 新块槽 0 直接取走
                }
                continue;
            }
            Chunk* const C = chunkOf(Head);
            uint32_t const Next = linkOf(C, Head % SlotsPerChunk);
            if (FreeHead.compare_exchange_weak(Head, Next, std::memory_order_acq_rel,
                                               std::memory_order_acquire)) {
                Allocated.fetch_add(1, std::memory_order_relaxed);
                return Head;
            }
        }
    }

    // 归还槽(任意线程): 无锁 CAS 压栈
    void free(uint32_t Slot) noexcept {
        Allocated.fetch_sub(1, std::memory_order_relaxed);
        pushSlotRaw(chunkOf(Slot), Slot % SlotsPerChunk, Slot);
    }

    // 槽位 → 负载地址(任意线程; 槽位在占用期内地址稳定)
    [[nodiscard]] void* data(uint32_t Slot) const {
        return chunkOf(Slot)->Data + (Slot % SlotsPerChunk) * MaxPayloadSize;
    }

private:
    // 加锁扩容一个块(冷路径),返回新块首槽(块内槽 0,不并入空闲链)。
    uint32_t growChunkLocked() {
        void* Raw = AllocatorFacade::allocatePersistent(sizeof(Chunk), alignof(Chunk));
        Chunks.emplace_back(static_cast<Chunk*>(Raw));
        uint32_t const Base = static_cast<uint32_t>((Chunks.size() - 1) * SlotsPerChunk);
        Chunk* const NewChunk = Chunks.back().get();
        // 新块槽 1..N-1 以与 free 相同的 CAS 协议压栈(锁内直接用裸块指针)
        for (uint32_t I = 1; I < SlotsPerChunk; ++I) {
            pushSlotRaw(NewChunk, I, Base + I);
        }
        return Base;
    }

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

    std::vector<std::unique_ptr<Chunk, ChunkDeleter>,
                EngineAllocator<std::unique_ptr<Chunk, ChunkDeleter>>> Chunks;
    std::atomic<uint32_t> FreeHead{EmptyNodeIndex};
    std::atomic<uint32_t> Allocated{0};
    mutable std::mutex Mutex;   // 保护 Chunks 块表与扩容(冷路径)
};

// ---- 延迟环:定长 SPSC,owner 线程独占,零原子;水位线防重入 ----
// Head/Tail/Watermark 为单调递增计数器(索引时才 & Mask):若计数也回绕,
// (Tail - Head) == Capacity 的判满在回绕后失效,环满会被静默覆盖。
// 内存: 缓冲经 AllocatorFacade 一次性分配,init/deinit 成对。
struct DeferredRing {
    void init(uint32_t CapacityPow2) {
        Capacity = CapacityPow2;
        Mask     = Capacity - 1;
        void* Raw = AllocatorFacade::allocate(Capacity * sizeof(EventPacket), alignof(EventPacket));
        Buf = static_cast<EventPacket*>(Raw);
        for (uint32_t I = 0; I < Capacity; ++I) {
            std::construct_at(Buf + I);
        }
    }
    void deinit() noexcept {
        if (Buf == nullptr) {
            return;
        }
        for (uint32_t I = 0; I < Capacity; ++I) {
            std::destroy_at(Buf + I);
        }
        AllocatorFacade::deallocate(Buf, Capacity * sizeof(EventPacket), alignof(EventPacket));
        Buf = nullptr;
    }
    [[nodiscard]] bool full() const noexcept { return (Tail - Head) == Capacity; }
    [[nodiscard]] EventPacket& slot(uint32_t Index) noexcept { return Buf[Index & Mask]; }

    EventPacket* Buf = nullptr;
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

// ---- 跨线程 inbox(仅 ThreadSafe 总线构造;任意线程投递) ----
using RealInbox = MPMCQueue<EventPacket, InboxCapacity>;

// ---- 内省原始条目(EventHub::dump 补全模块名) ----
struct RawEventEntry {
    std::string EventName;
    std::vector<uint32_t, EngineAllocator<uint32_t>> PublisherIndices;
    std::vector<uint32_t, EngineAllocator<uint32_t>> ListenerIndices;
    uint32_t CallbackCount  = 0;
    uint32_t PoolSlotsInUse = 0;
};

// ---- 事件槽位(registerEvent 创建;生命周期与总线一致) ----
struct EventSlot {
    RoleSet Publishers;   // 发布资格集合
    RoleSet Listeners;    // 监听资格集合
    OversizePool Pool;    // 该事件的超大负载池(≤96B 事件永不触碰)
    TypeSlot Calls;       // 实际挂接的回调链表
};

// ============================================================================
// Bus — 单总线实现(线程安全与否由运行期 BusOptions::ThreadSafe 决定)
// ============================================================================
class Bus {
    // 捕获回调的堆 thunk:订阅时分配一次,退订/总线析构时归还(冷路径)
    template <class E, class Callable>
    struct CallbackThunk {
        Callable Cb;
    };

public:
    Bus(std::string_view InTag, BusOptions const& Options);
    ~Bus();

    Bus(Bus const&)            = delete;
    Bus& operator=(Bus const&) = delete;
    Bus(Bus&&)                 = delete;
    Bus& operator=(Bus&&)      = delete;

    // ---- 声明 / 资格(仅经 BusOwner;owner 线程,冷路径) ----
    template <Event E>
    PublishHandle<E> doRegisterEvent(ModuleId Declarer, PoolOptions const& PoolOpts) {
        checkOwnerThread();
        uint32_t const TypeIndex = EventMetaInfo<E>::index();
        ensureSlotCapacity(TypeIndex);
        assert(Slots[TypeIndex] == nullptr && "EventBus::registerEvent: 事件已声明");
        if (Slots[TypeIndex] != nullptr) [[unlikely]] {
            return PublishHandle<E>(this, Declarer);   // Release 幂等
        }
        Slots[TypeIndex] = makeAllocated<EventSlot>();
        Slots[TypeIndex]->Pool.init(PoolOpts.InitialChunks);
        Slots[TypeIndex]->Publishers.add(Declarer.Index);   // 自动发布资格
        Slots[TypeIndex]->Listeners.add(Declarer.Index);    // 自动监听资格(角色;回调另挂)
        ++Stats.DeclaredEvents;
        return PublishHandle<E>(this, Declarer);
    }

    template <Event E>
    PublishHandle<E> doGrantPublisher(ModuleId M) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return PublishHandle<E>(this, M);
        }
        if (Slot->Publishers.add(M.Index)) {
            ++Stats.GrantedPublishers;
        }
        return PublishHandle<E>(this, M);
    }

    template <Event E>
    void doRevokePublisher(ModuleId M) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return;
        }
        if (Slot->Publishers.remove(M.Index)) {
            ++Stats.RevokedPublishers;
        }
    }

    template <Event E>
    void doRevokeListener(ModuleId M) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return;
        }
        Slot->Listeners.remove(M.Index);
    }

    template <Event E>
    void doUnregisterEvent() {
        checkOwnerThread();
        uint32_t const TypeIndex = EventMetaInfo<E>::index();
        if (TypeIndex >= Slots.size() || Slots[TypeIndex] == nullptr) {
            return;
        }
        assert(Slots[TypeIndex]->Calls.Head == EmptyNodeIndex &&
               "EventBus::unregisterEvent: 存在未退订的回调(句柄须先析构)");
        Slots[TypeIndex].reset();   // 槽位与事件池整体销毁
    }

    // ---- 订阅(仅经 BusView;owner 线程) ----
    // 纯观察回调(任意事件;可中断事件上观察者不可消费)。
    template <Event E>
    SubscriptionHandle doSubscribeFree(ModuleId M, void (*Fn)(const E&), uint32_t TimesLimit) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return {};
        }
        return doSubscribeImpl<E>(M, TimesLimit, &Bus::invokeFreePlain<E>, userdataOf(Fn),
                                  nullptr, Slot);
    }

    // 可消费回调(仅可中断事件;要求发布资格 —— 消费权随发布资格)。
    template <Event E>
    SubscriptionHandle doSubscribeFreeInterruptible(ModuleId M, void (*Fn)(const E&, bool&),
                                                    uint32_t TimesLimit) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return {};
        }
        assert(Slot->Publishers.contains(M.Index) &&
               "EventBus: 可消费回调(带 Consumed 参数)要求发布资格, 请先经 BusOwner::grantPublisher 获得");
        return doSubscribeImpl<E>(M, TimesLimit, &Bus::invokeFreeInterruptible<E>,
                                  userdataOf(Fn), nullptr, Slot);
    }

    template <Event E, class Callable>
    SubscriptionHandle doSubscribeCallable(ModuleId M, uint32_t TimesLimit, Callable&& Cb) {
        checkOwnerThread();
        EventSlot* Slot = requireDeclared(EventMetaInfo<E>::index());
        if (Slot == nullptr) [[unlikely]] {
            return {};
        }
        EEventRole const Role = Slot->Publishers.contains(M.Index) ? EEventRole::Owner
                                                                   : EEventRole::Listener;
        using Decayed = std::decay_t<Callable>;
        void (*Fn)(EventPacket&, void*) = nullptr;
        if constexpr (InterruptibleEvent<E>) {
            constexpr bool HasConsumerForm = std::is_invocable_v<Decayed&, const E&, bool&>;
            constexpr bool HasObserverForm = std::is_invocable_v<Decayed&, const E&>;
            // 桥形态选择必须 if constexpr 分层: 运行时 if 的两个分支都会实例化,
            // 若回调只有单一形态, 实例化另一形态的桥会因调用不匹配而编译失败。
            if constexpr (HasObserverForm) {
                if constexpr (HasConsumerForm) {
                    // 双形态: 拥有发布资格走可消费桥(可中止扇出), 否则观察桥
                    Fn = (Role == EEventRole::Owner)
                             ? static_cast<void (*)(EventPacket&, void*)>(&Bus::invokeThunkInterruptible<E, Decayed>)
                             : static_cast<void (*)(EventPacket&, void*)>(&Bus::invokeThunkPlain<E, Decayed>);
                } else {
                    Fn = &Bus::invokeThunkPlain<E, Decayed>;
                }
            } else if constexpr (HasConsumerForm) {
                // 仅可消费形态: 编译期已限定签名, 运行期要求发布资格
                assert(Role == EEventRole::Owner &&
                       "EventBus: 可消费回调(带 Consumed 参数)要求发布资格, 请先经 BusOwner::grantPublisher 获得");
                Fn = &Bus::invokeThunkInterruptible<E, Decayed>;
            }
        } else {
            Fn = &Bus::invokeThunkPlain<E, Decayed>;
        }
        assert(Fn != nullptr && "EventBus: 回调形态无法适配");
        void* Raw = AllocatorFacade::allocate(sizeof(CallbackThunk<E, Decayed>),
                                              alignof(CallbackThunk<E, Decayed>));
        CallbackThunk<E, Decayed>* ThunkPtr = nullptr;
        PICTOR_TRY {
            ThunkPtr = std::construct_at(static_cast<CallbackThunk<E, Decayed>*>(Raw),
                                         std::forward<Callable>(Cb));
        }
        PICTOR_CATCH_ALL {
            AllocatorFacade::deallocate(Raw, sizeof(CallbackThunk<E, Decayed>),
                                        alignof(CallbackThunk<E, Decayed>));
            PICTOR_RETHROW;
        }
        return doSubscribeImpl<E>(M, TimesLimit, Fn, ThunkPtr, &Bus::deleteThunk<E, Decayed>, Slot);
    }

    // ---- 发布(仅经 PublishHandle;emit/emitDeferred 限 owner 线程) ----
    template <Event E, class... A>
    void doEmit(ModuleId M, A&&... Args) {
        checkOwnerThread();
        uint32_t const TypeIndex = EventMetaInfo<E>::index();
        EventSlot* Slot = requireDeclared(TypeIndex);
        if (Slot == nullptr) [[unlikely]] {
            return;
        }
        assert(Slot->Publishers.contains(M.Index) &&
               "EventBus::emit: 模块不具备该事件的发布资格(未被授予或已被撤销)");
        if (Slot->Calls.Head == EmptyNodeIndex) {
            return;   // 无订阅者:零成本返回
        }
        EventPacket Pkt;
        constructPayload<E>(Pkt, TypeIndex, *Slot, std::forward<A>(Args)...);
        ++Stats.EmittedImmediate;
        DispatchScope Scope(DispatchDepth);   // RAII: 回调异常同样回退深度
        dispatchNow(*Slot, Pkt);
    }

    template <Event E, class... A>
    void doEmitDeferred(ModuleId M, A&&... Args) {
        checkOwnerThread();
        uint32_t const TypeIndex = EventMetaInfo<E>::index();
        EventSlot* Slot = requireDeclared(TypeIndex);
        if (Slot == nullptr) [[unlikely]] {
            return;
        }
        assert(Slot->Publishers.contains(M.Index) &&
               "EventBus::emitDeferred: 模块不具备该事件的发布资格(未被授予或已被撤销)");
        if (Deferred.full()) {
            onOverflow<E>(false);
            return;
        }
        // constructPayload 会先析构槽内残留(flush 移出后遗留的已移动内联对象),
        // 再原位构造新负载 —— 满环回调内重入 emitDeferred 亦不会覆盖正在派发
        // 的事件(该事件已被 flush 移出环, 驻留在派发栈上)。
        EventPacket& RingSlot = Deferred.slot(Deferred.Tail);
        constructPayload<E>(RingSlot, TypeIndex, *Slot, std::forward<A>(Args)...);
        ++Deferred.Tail;   // 单调计数,索引时 & Mask;u32 回绕按 2^32 计
        ++Stats.EmittedDeferred;
    }

    // 跨线程投递:唯一线程安全入口(仅 ThreadSafe 总线,任意线程)。
    // 注意: 本入口不校验发布资格(跨线程不触角色表);契约 = PublishHandle
    // 仅经 grantPublisher/registerEvent 发放。事件声明与槽位表结构须在
    // 初始化期完成(运行期不增删槽位), 否则与 owner 线程存在结构竞争。
    template <Event E, class... A>
    void doPushInbox(ModuleId, A&&... Args) {
        assert(ThreadSafe && InboxStore != nullptr && "EventBus::pushInbox: 仅限 ThreadSafe 总线");
        if (InboxStore == nullptr) [[unlikely]] {
            onOverflow<E>(true);   // Release 兜底: 丢弃
            return;
        }
        uint32_t const TypeIndex = EventMetaInfo<E>::index();
        assert(TypeIndex < Slots.size() && Slots[TypeIndex] != nullptr &&
               "EventBus::pushInbox: 事件未声明(声明须在初始化期完成)");
        EventSlot* Slot = TypeIndex < Slots.size() ? Slots[TypeIndex].get() : nullptr;
        if (Slot == nullptr) [[unlikely]] {
            onOverflow<E>(true);   // Release 兜底: 丢弃
            return;
        }
        EventPacket Pkt;
        constructPayload<E>(Pkt, TypeIndex, *Slot, std::forward<A>(Args)...);
        if (InboxStore->tryPush(Pkt)) {   // 入队成功才移动转移所有权;失败时 Pkt 完好
            Stats.EmittedInbox.fetch_add(1, std::memory_order_relaxed);
        } else {
            release(Pkt);   // 丢弃:归还负载(队列已满)
            onOverflow<E>(true);
        }
    }

    // ---- flush / 退订 / 查询(非模板实现见 EventBus.cpp) ----
    uint32_t doFlush();
    void doUnsubscribe(uint32_t Node, uint32_t Generation);
    [[nodiscard]] bool doCheckPublisherRole(uint32_t TypeIndex, uint32_t ModuleIndex) const;
    uint32_t doCountLiveCallbacks(uint32_t TypeIndex);
    void doCollectDebugEntries(std::vector<RawEventEntry, EngineAllocator<RawEventEntry>>& Out);

    [[nodiscard]] std::string_view name() const noexcept { return Tag; }
    [[nodiscard]] bool isThreadSafe() const noexcept { return ThreadSafe; }
    [[nodiscard]] BusStats const& stats() const noexcept { return Stats; }

    // 订阅句柄退订蹦床(句柄侧类型擦除入口)。
    static void unsubscribeTrampoline(void* BusPtr, uint32_t Node, uint32_t Generation);

private:
    // 派发深度守卫: 回调异常等所有退出路径统一回退(替代手工 ++/-- 的泄漏窗口)
    class DispatchScope {
    public:
        explicit DispatchScope(uint32_t& Depth) noexcept : DepthRef(Depth) { ++DepthRef; }
        ~DispatchScope() noexcept { --DepthRef; }
        DispatchScope(DispatchScope const&)            = delete;
        DispatchScope& operator=(DispatchScope const&) = delete;

    private:
        uint32_t& DepthRef;
    };

    void checkOwnerThread() const {
#ifndef NDEBUG
        assert(OwnerThreadId == std::this_thread::get_id() &&
               "EventBus: 违反总线线程契约(非 owner 线程访问)");
#endif
    }

    void ensureSlotCapacity(uint32_t TypeIndex) {
        while (Slots.size() <= TypeIndex) {
            Slots.emplace_back();
        }
    }

    EventSlot* requireDeclared(uint32_t TypeIndex) {
        ensureSlotCapacity(TypeIndex);
        assert(Slots[TypeIndex] != nullptr &&
               "EventBus: 事件未在总线上声明(缺失 BusOwner::registerEvent)");
        return Slots[TypeIndex].get();
    }

    // ---- 负载构造 / 归还 ----
    template <Event E, class... A>
    void constructPayload(EventPacket& Pkt, uint32_t TypeIndex, EventSlot& Slot, A&&... Args) {
        // 槽位复用(延迟环移出后的残留 / 复用包): 先析构残留负载; 池化残留
        // (防御性: 正常移动已转移所有权, 不应出现)归还槽位。
        const bool WasPooled = (Pkt.Flags & PooledFlag) != 0;
        uint32_t const OldSlot = WasPooled ? Pkt.pooledSlot() : 0;
        Pkt.destroySelf();   // 析构负载并清空生命周期钩子
        if (WasPooled) {
            Slot.Pool.free(OldSlot);
        }

        Pkt.TypeIndex   = TypeIndex;
        Pkt.PayloadSize = static_cast<uint16_t>(sizeof(E));
        Pkt.Seq         = 0;
        void* Where = Pkt.InlineStorage;
        if constexpr (sizeof(E) > InlineSize) {
            uint32_t const NewSlot = Slot.Pool.alloc();
            Stats.OversizeAllocated.fetch_add(1, std::memory_order_relaxed);
            Where = Slot.Pool.data(NewSlot);
            Pkt.Flags |= PooledFlag;
            Pkt.setPooled(Where, NewSlot);
        }
        // 事件构造可能抛出(用户类型构造失败): 池化路径须归还已取出的槽位,
        // 否则每次构造失败泄漏一个槽(池只有固定 chunk, 反复失败会耗尽)。
        // PICTOR_TRY 兼容无异常构建(此时 construct_at 不可能抛出, catch 体为死代码)。
        PICTOR_TRY {
            std::construct_at(reinterpret_cast<E*>(Where), std::forward<A>(Args)...);
        }
        PICTOR_CATCH_ALL {
            if constexpr (sizeof(E) > InlineSize) {
                Stats.OversizeAllocated.fetch_sub(1, std::memory_order_relaxed);
                Slot.Pool.free(Pkt.pooledSlot());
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
    void release(EventPacket& Pkt);

    // ---- 扇出(非模板实现见 EventBus.cpp;单次间接调用,零分配零锁) ----
    void dispatchNow(EventSlot& Slot, EventPacket& Pkt);
    void dispatchNow(EventPacket& Pkt);

    void sweepTombstones();
    void unlinkAndFree(uint32_t Node, SubscriptNode& NodeRef);
    void appendToList(TypeSlot& Slot, uint32_t Node);

    template <Event E>
    void onOverflow(bool FromInbox) {
        if (FromInbox) {
            Stats.DroppedInbox.fetch_add(1, std::memory_order_relaxed);
        } else {
            ++Stats.DroppedDeferred;
        }
        if (!OverflowLogged.exchange(true, std::memory_order_relaxed)) {
            LOG_WARNING(LogEventBus, "EventBus[{}]: 队列溢出, 事件 {} 被丢弃(后续丢弃仅计数)",
                        Tag, EventTypeRegistry::instance().nameOf(EventMetaInfo<E>::index()));
        }
        assert(false && "EventBus 队列溢出(Debug 策略: 断言; Release 策略: 丢弃 + 计数)");
    }

    // ---- 挂接核心 ----
    template <Event E>
    SubscriptionHandle doSubscribeImpl(ModuleId M, uint32_t TimesLimit,
                                       void (*Fn)(EventPacket&, void*), void* Userdata,
                                       void (*DeleteUser)(void*), EventSlot* Slot) {
        EEventRole const Role = Slot->Publishers.contains(M.Index) ? EEventRole::Owner
                                                                   : EEventRole::Listener;
        Slot->Listeners.add(M.Index);   // 订阅即注册监听资格(角色即数据)
        SubscriptNode Node;             // 冷路径:构造后 append 入池
        Node.Next           = EmptyNodeIndex;
        Node.Prev           = EmptyNodeIndex;
        Node.TypeIndex      = EventMetaInfo<E>::index();
        Node.Owner          = M;
        Node.RoleAtAttach   = Role;     // 挂接时快照:决定回调形态与消费权
        Node.Fn             = Fn;
        Node.Userdata       = Userdata;
        Node.DeleteUser     = DeleteUser;
        Node.TimesRemaining = TimesLimit;   // 0 = 无限;1 = once;N = 前 N 次
        Node.IsTombstone    = false;
        auto It = NodePool.append(std::move(Node));
        uint32_t const SlotIndex = static_cast<uint32_t>(NodePool.getSlotIndex(It));
        if (Generations.size() <= SlotIndex) {
            Generations.resize(SlotIndex + 1, 0);
        }
        appendToList(Slot->Calls, SlotIndex);
        return SubscriptionHandle(this, &Bus::unsubscribeTrampoline, SlotIndex,
                                  Generations[SlotIndex]);
    }

    // ---- 编译期生成的桥:类型擦除只在订阅时发生,派发只做一次间接调用 ----
    // 纯观察(任意事件;可中断事件上观察者不可消费)
    template <class E>
    static void invokeFreePlain(EventPacket& Pkt, void* Userdata) {
        void (*Fn)(const E&) = nullptr;
        std::memcpy(&Fn, &Userdata, sizeof(Fn));
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        Fn(Ev);
    }
    // 可消费(仅可中断事件;挂接前已断言发布资格)
    template <class E>
    static void invokeFreeInterruptible(EventPacket& Pkt, void* Userdata) {
        void (*Fn)(const E&, bool&) = nullptr;
        std::memcpy(&Fn, &Userdata, sizeof(Fn));
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        bool Consumed = false;
        Fn(Ev, Consumed);
        if (Consumed) {
            Pkt.Flags |= ConsumedFlag;
        }
    }
    template <class E, class Callable>
    static void invokeThunkPlain(EventPacket& Pkt, void* Userdata) {
        auto* Self = static_cast<CallbackThunk<E, Callable>*>(Userdata);
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        Self->Cb(Ev);
    }
    template <class E, class Callable>
    static void invokeThunkInterruptible(EventPacket& Pkt, void* Userdata) {
        auto* Self = static_cast<CallbackThunk<E, Callable>*>(Userdata);
        const E& Ev = *std::launder(reinterpret_cast<const E*>(Pkt.payload()));
        bool Consumed = false;
        Self->Cb(Ev, Consumed);
        if (Consumed) {
            Pkt.Flags |= ConsumedFlag;
        }
    }
    template <class E, class Callable>
    static void deleteThunk(void* Userdata) {
        auto* Self = static_cast<CallbackThunk<E, Callable>*>(Userdata);
        std::destroy_at(Self);
        AllocatorFacade::deallocate(Self, sizeof(CallbackThunk<E, Callable>),
                                    alignof(CallbackThunk<E, Callable>));
    }

    template <class FnPtr>
    static void* userdataOf(FnPtr Fn) noexcept {
        static_assert(sizeof(FnPtr) <= sizeof(void*), "函数指针应不大于 void*");
        void* Out = nullptr;
        std::memcpy(&Out, &Fn, sizeof(Fn));
        return Out;
    }

    // ---- 成员 ----
    std::thread::id OwnerThreadId;   // 创建时运行时捕获
    std::string Tag;
    bool ThreadSafe = false;

    using SlotPtr = std::unique_ptr<EventSlot, AllocatedDeleter<EventSlot>>;
    using SlotVec = std::vector<SlotPtr, EngineAllocator<SlotPtr>>;
    SlotVec Slots;   // 槽位表:按全局事件稠密索引寻址
    std::vector<uint32_t, EngineAllocator<uint32_t>> Generations;  // 每节点槽位代数:防令牌 ABA
    ObjectPool<SubscriptNode, EngineAllocator<SubscriptNode>> NodePool;
    DeferredRing Deferred;
    std::unique_ptr<RealInbox, AllocatedDeleter<RealInbox>> InboxStore;  // 仅 ThreadSafe

    BusStats Stats;
    uint32_t DispatchDepth = 0;
    uint64_t Seq = 0;
    std::atomic<bool> OverflowLogged{false};
};

} // namespace infra::eventbus

namespace infra {

// ============================================================================
// 能力句柄模板成员(总线完整后的定义)
// ============================================================================

// ---- SubscriptionHandle ----
// 注意:必须把参数直接传给 make_shared 原地构造,不能先造临时 Control ——
// 临时 Control 的析构会触发自动退订,把刚建立的订阅撤销掉。
inline SubscriptionHandle::SubscriptionHandle(void* BusPtr,
                                              void (*UnsubscribeFn)(void*, uint32_t, uint32_t),
                                              uint32_t Node, uint32_t Generation)
    : Control_(std::make_shared<Control>(BusPtr, UnsubscribeFn, Node, Generation)) {
}

inline void SubscriptionHandle::reset() noexcept {
    if (Control_ && Control_->Active && Control_->BusPtr) {
        Control_->UnsubscribeFn(Control_->BusPtr, Control_->Node, Control_->Generation);
        Control_->Active = false;
    }
    Control_.reset();
}

inline bool SubscriptionHandle::isActive() const noexcept {
    return Control_ && Control_->Active;
}

inline SubscriptionHandle::Control::~Control() {
    if (Active && BusPtr) {
        UnsubscribeFn(BusPtr, Node, Generation);
    }
}

// ---- PublishHandle ----
template <Event E>
template <class... A>
void PublishHandle<E>::emit(A&&... Args) {
    assert(B != nullptr && "PublishHandle::emit: 空句柄(未获得发布资格)");
    B->template doEmit<E>(M, std::forward<A>(Args)...);
}

template <Event E>
template <class... A>
void PublishHandle<E>::emitDeferred(A&&... Args) {
    assert(B != nullptr && "PublishHandle::emitDeferred: 空句柄(未获得发布资格)");
    B->template doEmitDeferred<E>(M, std::forward<A>(Args)...);
}

template <Event E>
template <class... A>
void PublishHandle<E>::pushInbox(A&&... Args) {
    assert(B != nullptr && "PublishHandle::pushInbox: 空句柄(未获得发布资格)");
    B->template doPushInbox<E>(M, std::forward<A>(Args)...);
}

// ---- BusOwner ----
template <Event E>
PublishHandle<E> BusOwner::registerEvent(ModuleId Declarer, PoolOptions const& Pool) {
    assert(B != nullptr && "BusOwner::registerEvent: 空句柄");
    assertModuleRegistered(Declarer);
    PublishHandle<E> Handle = B->template doRegisterEvent<E>(Declarer, Pool);
    LOG_DEBUG(LogEventBus, "EventBus[{}]: 声明事件 {} (模块 {})",
              B->name(), impl::stripTypeName(impl::typeName<E>()),
              EventHub::self().findModuleName(Declarer));
    return Handle;
}

template <Event E>
PublishHandle<E> BusOwner::grantPublisher(ModuleId M) {
    assert(B != nullptr && "BusOwner::grantPublisher: 空句柄");
    assertModuleRegistered(M);
    PublishHandle<E> Handle = B->template doGrantPublisher<E>(M);
    LOG_DEBUG(LogEventBus, "EventBus[{}]: 授予模块 {} 事件 {} 的发布资格",
              B->name(), EventHub::self().findModuleName(M),
              impl::stripTypeName(impl::typeName<E>()));
    return Handle;
}

template <Event E>
void BusOwner::revokePublisher(ModuleId M) {
    assert(B != nullptr && "BusOwner::revokePublisher: 空句柄");
    B->template doRevokePublisher<E>(M);
    LOG_DEBUG(LogEventBus, "EventBus[{}]: 撤销模块 {} 事件 {} 的发布资格",
              B->name(), EventHub::self().findModuleName(M),
              impl::stripTypeName(impl::typeName<E>()));
}

template <Event E>
void BusOwner::revokeListener(ModuleId M) {
    assert(B != nullptr && "BusOwner::revokeListener: 空句柄");
    B->template doRevokeListener<E>(M);
    LOG_DEBUG(LogEventBus, "EventBus[{}]: 撤销模块 {} 事件 {} 的监听资格",
              B->name(), EventHub::self().findModuleName(M),
              impl::stripTypeName(impl::typeName<E>()));
}

template <Event E>
void BusOwner::unregisterEvent() {
    assert(B != nullptr && "BusOwner::unregisterEvent: 空句柄");
    B->template doUnregisterEvent<E>();
    LOG_DEBUG(LogEventBus, "EventBus[{}]: 移除事件 {}",
              B->name(), impl::stripTypeName(impl::typeName<E>()));
}

inline uint32_t BusOwner::flush() {
    assert(B != nullptr && "BusOwner::flush: 空句柄");
    return B->doFlush();
}

inline BusView BusOwner::view() const {
    assert(B != nullptr && "BusOwner::view: 空句柄");
    return BusView(B);
}

inline std::string_view BusOwner::name() const noexcept {
    return B != nullptr ? B->name() : std::string_view{};
}

inline std::string_view BusView::name() const noexcept {
    return B != nullptr ? B->name() : std::string_view{};
}

// ---- BusView::subscribe(订阅即注册监听资格) ----
template <Event E>
SubscriptionHandle BusView::subscribe(ModuleId M, void (*Fn)(const E&)) {
    assert(B != nullptr && "BusView::subscribe: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeFree<E>(M, Fn, 0);
}

template <Event E>
    requires InterruptibleEvent<E>
SubscriptionHandle BusView::subscribe(ModuleId M, void (*Fn)(const E&, bool&)) {
    assert(B != nullptr && "BusView::subscribe: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeFreeInterruptible<E>(M, Fn, 0);
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribe(ModuleId M, R (C::*Pm)(A...), C* Obj) {
    assert(B != nullptr && "BusView::subscribe: 空视图");
    assertModuleRegistered(M);
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, 0, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, 0, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribe(ModuleId M, R (C::*Pm)(A...) const, const C* Obj) {
    assert(B != nullptr && "BusView::subscribe: 空视图");
    assertModuleRegistered(M);
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, 0, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, 0, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class Callable>
    requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
SubscriptionHandle BusView::subscribe(ModuleId M, Callable&& Cb) {
    assert(B != nullptr && "BusView::subscribe: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeCallable<E>(M, 0, std::forward<Callable>(Cb));
}

// ---- BusView::subscribeOnce ----
template <Event E>
SubscriptionHandle BusView::subscribeOnce(ModuleId M, void (*Fn)(const E&)) {
    assert(B != nullptr && "BusView::subscribeOnce: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeFree<E>(M, Fn, 1);
}

template <Event E>
    requires InterruptibleEvent<E>
SubscriptionHandle BusView::subscribeOnce(ModuleId M, void (*Fn)(const E&, bool&)) {
    assert(B != nullptr && "BusView::subscribeOnce: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeFreeInterruptible<E>(M, Fn, 1);
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribeOnce(ModuleId M, R (C::*Pm)(A...), C* Obj) {
    assert(B != nullptr && "BusView::subscribeOnce: 空视图");
    assertModuleRegistered(M);
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, 1, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, 1, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribeOnce(ModuleId M, R (C::*Pm)(A...) const, const C* Obj) {
    assert(B != nullptr && "BusView::subscribeOnce: 空视图");
    assertModuleRegistered(M);
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, 1, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, 1, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class Callable>
    requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
SubscriptionHandle BusView::subscribeOnce(ModuleId M, Callable&& Cb) {
    assert(B != nullptr && "BusView::subscribeOnce: 空视图");
    assertModuleRegistered(M);
    return B->template doSubscribeCallable<E>(M, 1, std::forward<Callable>(Cb));
}

// ---- BusView::subscribeFor ----
template <Event E>
SubscriptionHandle BusView::subscribeFor(ModuleId M, uint32_t Times, void (*Fn)(const E&)) {
    assert(B != nullptr && "BusView::subscribeFor: 空视图");
    assertModuleRegistered(M);
    assert(Times >= 1 && "BusView::subscribeFor: Times 必须 ≥ 1");
    return B->template doSubscribeFree<E>(M, Fn, Times);
}

template <Event E>
    requires InterruptibleEvent<E>
SubscriptionHandle BusView::subscribeFor(ModuleId M, uint32_t Times, void (*Fn)(const E&, bool&)) {
    assert(B != nullptr && "BusView::subscribeFor: 空视图");
    assertModuleRegistered(M);
    assert(Times >= 1 && "BusView::subscribeFor: Times 必须 ≥ 1");
    return B->template doSubscribeFreeInterruptible<E>(M, Fn, Times);
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribeFor(ModuleId M, uint32_t Times, R (C::*Pm)(A...), C* Obj) {
    assert(B != nullptr && "BusView::subscribeFor: 空视图");
    assertModuleRegistered(M);
    assert(Times >= 1 && "BusView::subscribeFor: Times 必须 ≥ 1");
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, Times, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, Times, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class C, class R, class... A>
    requires EventMemberSignature<E, A...>
SubscriptionHandle BusView::subscribeFor(ModuleId M, uint32_t Times, R (C::*Pm)(A...) const, const C* Obj) {
    assert(B != nullptr && "BusView::subscribeFor: 空视图");
    assertModuleRegistered(M);
    assert(Times >= 1 && "BusView::subscribeFor: Times 必须 ≥ 1");
    if constexpr (InterruptibleEvent<E> &&
                  std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>) {
        return B->template doSubscribeCallable<E>(
            M, Times, [Pm, Obj](const E& Ev, bool& Consumed) { (Obj->*Pm)(Ev, Consumed); });
    } else {
        return B->template doSubscribeCallable<E>(
            M, Times, [Pm, Obj](const E& Ev) { (Obj->*Pm)(Ev); });
    }
}

template <Event E, class Callable>
    requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
SubscriptionHandle BusView::subscribeFor(ModuleId M, uint32_t Times, Callable&& Cb) {
    assert(B != nullptr && "BusView::subscribeFor: 空视图");
    assertModuleRegistered(M);
    assert(Times >= 1 && "BusView::subscribeFor: Times 必须 ≥ 1");
    return B->template doSubscribeCallable<E>(M, Times, std::forward<Callable>(Cb));
}

} // namespace infra

#endif // PICTOR_EVENTBUS_IMPL_HPP
