# EventBus — 解耦角色化事件总线

## 1. 设计目标

事件、总线、订阅、发布、回调五个原语完全解耦,各自独立时序;总线之间以"角色"建立单向数据流:

1. **创建总线** = 空信道:不订阅、不发布、不知道任何事件。
2. **事件类型** = 全局(C++ 类型 + 稠密索引),与总线无关。
3. **声明事件** = 在某总线上建槽位 + 事件池;声明者自动获得发布 + 监听资格,并直接获得发布能力。
4. **注册资格** = 发布资格只能由总线所有者授予;监听资格开放(订阅即注册)。
5. **挂接回调** = 资格是权限、回调是行为,两者分离;回调可后挂、可换、可摘。

引擎对系统总线只能拿到只读视图(BusView),视图类型上不存在声明/授予/发布入口,
"引擎只能监听系统总线、不能往系统总线加东西或发事件"由类型形状保证,不是约定。

## 2. 文件结构

| 文件 | 职责 |
|---|---|
| `Event.hpp` | 事件词汇:Event / InterruptibleEvent concept、128B EventPacket、类型注册表、稠密索引 |
| `EventHub.hpp` | 公共 API:EventHub 注册中心、ModuleId、EEventRole、BusOwner / BusView / PublishHandle / SubscriptionHandle 句柄声明 |
| `EventHub.cpp` | 模块注册表与总线注册表的存储与实现 |
| `impl/EventBus.hpp` | 内部实现(infra::eventbus):Bus 总线、EventSlot 槽位、RoleSet 角色表、OversizePool 事件池、DeferredRing、句柄模板成员定义 |
| `impl/EventBus.cpp` | Bus 非模板实现:构造/析构、派发、flush、退订、内省 |
| `impl/TypeName.hpp` | 无 RTTI 的编译器内建类型名提取 |

包含约定:外部只 include `<infra/eventbus/EventHub.hpp>`(内部实现头在公共头末尾被包含,句柄模板定义对使用者完整可见)。

## 3. 权限模型(两层)

| 动作 | 所需能力 | 校验方式 |
|---|---|---|
| `createBus` | 任意模块 | Hub 加锁,get-or-create |
| `registerEvent<E>` | BusOwner | 编译期(BusView 无此成员)+ Debug 断言 |
| `grantPublisher<E>` | BusOwner | 编译期 + Debug 断言 |
| `emit<E>` | PublishHandle\<E\>(grant 时发放) | 结构保证;Debug 校验未撤销 |
| `subscribe<E>` | BusView(任何人) | 订阅即自动注册为监听者 |
| `unregisterEvent` / `removeBus` | BusOwner | 契约:相关句柄先析构 |
| `revokePublisher` / `revokeListener` | BusOwner | — |

事件级角色表是运行时数据(每槽位 `{Publishers, Listeners}`),可经 `EventHub::dump` 内省。
可中断事件的消费权随发布资格:具备发布资格的订阅者回调适配为 `void(const E&, bool& Consumed)`,
置位即停止后续扇出;纯监听者回调恒为 `void(const E&)`,不可消费、不可中止。

## 4. 数据结构

```cpp
// ModuleId:注册中心发放的稠密模块 token
struct ModuleId { uint32_t Index; };

// 事件角色:每个 (总线, 事件) 槽位上的资格,两 bit
enum class EEventRole : uint8_t { None, Publisher, Listener, Owner /* = 两者 */ };

// 事件槽位:registerEvent 创建,生命周期与总线一致
struct EventSlot {
    RoleSet Publishers;   // 发布资格集合(排序 vector<uint32_t>,二分查找)
    RoleSet Listeners;    // 监听资格集合
    OversizePool Pool;    // 该事件的超大负载池(≤96B 事件永不触碰)
    TypeSlot Calls;       // 实际挂接的回调链表 {Head, Tail}
};

// 订阅节点:驻留 ObjectPool,链表链接用池下标;代数防 ABA 由总线侧 Generations 维护
struct SubscriptNode {
    uint32_t Next, Prev, TypeIndex;
    ModuleId Owner;                     // 挂接回调的模块
    EEventRole RoleAtAttach;            // 挂接时资格:决定回调形态与消费权
    void (*Fn)(EventPacket&, void*);    // 派发热路径:一次间接调用
    void* Userdata;  void (*DeleteUser)(void*);
    uint32_t TimesRemaining;            // 0 = 无限;1 = once;N = 前 N 次
    bool IsTombstone;                   // 派发中退订:只打标,flush 末尾清扫
};

// 总线:按全局事件稠密索引寻址的槽位数组 + 延迟环 + inbox(仅 ThreadSafe)
struct Bus {
    std::thread::id OwnerThread;        // 创建时绑定,线程契约自此生效
    std::string Tag;  bool ThreadSafe;
    std::vector<unique_ptr<EventSlot>> Slots;
    ObjectPool<SubscriptNode> NodePool; // + Generations 代数数组
    DeferredRing Deferred;              // 定长 SPSC 环 + 水位线
    unique_ptr<MPMCQueue<EventPacket>> Inbox;
};
```

## 5. 关键流程伪代码

```cpp
// —— 创建总线(get-or-create;owner 线程 = 首次创建线程) ——
createBus(Tag, Options):
    lock(HubMutex)
    if Tag in Buses: return BusOwner(existing)
    Bus = allocate(Bus{Tag, Options})          // AllocatorFacade
    Bus.Deferred.init(nextPow2(Options.DeferredCapacity))
    if Options.ThreadSafe: Bus.Inbox = makeAllocated<MPMCQueue<EventPacket, 2048>>()
    Buses.append(Bus)                          // 追加顺序 = flushAll 顺序

// —— 声明事件:建槽 + 池 + 自动角色 ——
registerEvent<E>(Declarer, PoolOpts):
    checkOwnerThread()
    Slot = requireDeclared(index<E>())         // 未声明 → Debug 断言
    Slot.Pool.init(PoolOpts.InitialChunks)
    Slot.Publishers.add(Declarer.Index)        // 自动发布资格
    Slot.Listeners.add(Declarer.Index)         // 自动监听资格(角色;回调另挂)
    return PublishHandle<E>{Bus, Declarer}     // 声明即获得发布能力

// —— 授予发布资格(唯一发布入口) ——
grantPublisher<E>(M):
    checkOwnerThread()
    Slot = requireDeclared(index<E>())
    if Slot.Publishers.add(M.Index): Stats.GrantedPublishers++
    return PublishHandle<E>{Bus, M}

// —— 订阅(订阅即注册监听资格) ——
subscribe<E>(M, Cb):
    checkOwnerThread()
    Slot = requireDeclared(index<E>())
    Role = Slot.Publishers.contains(M) ? Owner : Listener
    Fn   = selectBridge<E>(Cb, Role)           // 编译期按形态分层,见下
    Slot.Listeners.add(M.Index)
    Node = {Owner=M, RoleAtAttach=Role, Fn, TimesRemaining=...}
    SlotIndex = NodePool.append(Node)
    appendToList(Slot.Calls, SlotIndex)        // 扇出顺序 = 挂接顺序(FIFO)
    return SubscriptionHandle(Bus, &unsubscribeTrampoline, SlotIndex, Generations[SlotIndex])

// —— 桥形态选择(可中断事件;运行时 Role × 编译期可调用形态) ——
selectBridge<E>(Cb, Role):
    if not InterruptibleEvent<E>:   return bridgePlain          // Cb(const E&)
    HasConsumer = invocable<Cb&, const E&, bool&>
    HasObserver = invocable<Cb&, const E&>
    if HasObserver and HasConsumer: return (Role == Owner) ? bridgeInterruptible : bridgePlain
    if HasObserver:                 return bridgePlain
    assert(Role == Owner)                                          // 仅可消费形态须发布资格
    return bridgeInterruptible

// —— 发布(要求发布资格;无订阅者零成本返回) ——
emit<E>(M, Args...):
    checkOwnerThread()
    Slot = requireDeclared(index<E>())
    assert(Slot.Publishers.contains(M))         // 撤销后旧句柄在此被拦(Debug)
    if Slot.Calls.Head == Empty: return
    Pkt = constructPayload<E>(Args...)          // ≤96B 内联零分配;否则取事件池槽
    dispatchNow(Slot, Pkt)

// —— 扇出(单次间接调用,零分配零锁;可中断事件被消费即停止) ——
dispatchNow(Slot, Pkt):
    try:
        Node = Slot.Calls.Head
        while Node != Empty:
            if not Node.IsTombstone:
                if Node.TimesRemaining == 1: Node.IsTombstone = true   // 限次先认领再调用
                else if Node.TimesRemaining != 0: Node.TimesRemaining--
                Node.Fn(Pkt, Node.Userdata)
                if Pkt.Flags & ConsumedFlag: break                    // 仅发布资格可置位
            Node = Node.Next
    catch: release(Pkt); throw                   // 回调抛出:先归还负载再重抛
    release(Pkt)

// —— flush(唯一释放点;inbox → 延迟环至水位线 → 清扫墓碑;seq 递增) ——
flush():
    checkOwnerThread(); assert(DispatchDepth == 0)
    Deferred.Watermark = Deferred.Tail
    while Count = Inbox.tryPopBulk(Batch, 64):   // 跨线程投递先于延迟环
        for Pkt in Batch[:Count]: Pkt.Seq = ++Seq; dispatchNow(Pkt)
    while Deferred.Head != Deferred.Watermark:   // 水位线防重入
        Pkt = move(Deferred.slot(Deferred.Head++))
        Pkt.Seq = ++Seq; dispatchNow(Pkt)
    sweepTombstones()

// —— 撤销 / 移除 ——
revokePublisher<E>(M): Slot.Publishers.remove(M)   // 旧 PublishHandle 失效(Debug 断言)
unregisterEvent<E>():  assert(Slot.Calls.Head == Empty)   // 契约:句柄先析构
                       Slots[index<E>()].reset()           // 池随槽销毁
removeBus(Tag): erase(Buses[Tag])                 // 总线析构兜底排空延迟环与 inbox
```

## 6. 使用示例

```cpp
// ===== Infra 初始化:系统总线 =====
auto& Hub = infra::EventHub::self();
ModuleId SysMod   = Hub.registerModule("Infra.System");
ModuleId InputMod = Hub.registerModule("Infra.Input");

BusOwner Sys = Hub.createBus("System", BusOptions{.ThreadSafe = true});

auto PubResize = Sys.registerEvent<WindowResized>(SysMod);      // 自动发布 + 监听资格
auto InputPub  = Sys.grantPublisher<WindowResized>(InputMod);   // 唯一发布入口

auto H = Sys.view().subscribe<WindowResized>(SysMod, onWindowResized);

InputPub.emit(1920, 1080);
InputPub.emitDeferred(1280, 720);
Hub.flushAll();                                                  // 主循环唯一释放点

// ===== 引擎初始化:自己的总线 + 只读监听系统 =====
ModuleId EngMod = Hub.registerModule("Engine.Core");
BusOwner Eng = Hub.createBus("Engine");
auto PubSpawn = Eng.registerEvent<ActorSpawned>(EngMod);
PubSpawn.emit(Entity, Transform);

BusView SysView = Hub.acquireBusView("System");                  // 只读视图
auto Listen = SysView.subscribe<WindowResized>(EngMod, [](WindowResized const& Ev) {
    Renderer.resize(Ev.Width, Ev.Height);                        // const&:不可消费
});

// 下列调用在引擎代码中编译失败(BusView 无这些成员):
//   SysView.emit<WindowResized>(...) / SysView.registerEvent<...>(...)
//   SysView.grantPublisher<...>(...)
```

## 7. 线程模型

| 操作 | 线程 | 说明 |
|---|---|---|
| `registerModule` / `createBus` / `acquireBusView` / `removeBus` / `dump` | 任意 | Hub 内部加锁(递归锁,冷路径) |
| `registerEvent` / `grantPublisher` / `revoke*` / `subscribe*` / `emit` / `emitDeferred` / `flush` | 总线 owner 线程 | Debug 断言,Release 零检查 |
| `pushInbox` | 任意线程 | 仅 ThreadSafe 总线;MPMC inbox;满则丢弃 + 计数 + 首次告警日志 |

契约:所有 wiring(声明/授予/订阅)在初始化期、owner 线程完成;运行期不增删槽位
(`pushInbox` 从生产者线程读取槽位与事件池,依赖该稳态)。

## 8. 内存与日志

- **分配器**:全部容器经 `EngineAllocator`;总线/槽位/inbox/延迟环缓冲/池块/回调 thunk
  经 `AllocatorFacade`(池块用 Persistent 生命周期提示)。不经过全局 new/delete。
- **事件池**:每事件槽位一池,分块平板 + 无锁 CAS free-list,槽位地址永不失效;
  `PoolOptions::InitialChunks` 可预分配;`dump` 可内省在用槽位。
- **日志**:`runtime::Logger`,`LogEventBus` 类别 —— 总线创建/声明/授予/撤销(DEBUG)、
  队列溢出(WARNING,每总线仅首次)。
- **事件包**:`EventPacket` 128B(16B 头 + 96B 内联 + 16B 生命周期钩子),
  ≤96B 事件零分配,96B~1024B 走池;移动/析构钩子构造时捕获,派发路径零注册表访问。

## 9. 代码定位

| 机制 | 位置 |
|---|---|
| Event / InterruptibleEvent concept | `Event.hpp` L39 / L49 |
| EventTypeRegistry(名字表、类型析构) | `Event.hpp` L62 |
| EventMetaInfo(稠密索引,首次访问分配一次) | `Event.hpp` L131 |
| EventPacket(128B 布局、内联/池化、生命周期钩子) | `Event.hpp` L153 |
| 订阅句柄 SubscriptionHandle(RAII、可拷贝、代际防 ABA) | `EventHub.hpp` L127 |
| 发布能力 PublishHandle\<E\>(emit / emitDeferred / pushInbox) | `EventHub.hpp` L158 |
| 总线所有权 BusOwner(registerEvent / grantPublisher / revoke / flush) | `EventHub.hpp` L191 |
| 只读视图 BusView(subscribe / once / for,无发布入口) | `EventHub.hpp` L265 |
| 注册中心 EventHub(createBus / acquireBusView / flushAll / dump) | `EventHub.hpp` L345 |
| 模块/总线注册表实现 | `EventHub.cpp` L20-L120 |
| 角色表 RoleSet(排序插入 + 二分查找) | `impl/EventBus.hpp` L72 |
| 超大事件池 OversizePool(无锁 free-list、分块增长) | `impl/EventBus.hpp` L135 |
| 延迟环 DeferredRing(水位线防重入) | `impl/EventBus.hpp` L251 |
| 事件槽位 EventSlot(角色表 + 池 + 回调链) | `impl/EventBus.hpp` L308 |
| 总线 Bus | `impl/EventBus.hpp` L318 |
| 声明事件 / 授予发布资格 | `impl/EventBus.hpp` L336 / L353 |
| 订阅核心(角色计算 + 桥选择 + 入链) | `impl/EventBus.hpp` L428 / L673 |
| 立即发布 / 延迟发布 / 跨线程投递 | `impl/EventBus.hpp` L479 / L499 / L526 |
| 负载构造(内联/池化、构造失败归还) | `impl/EventBus.hpp` L599 |
| 溢出策略(丢弃 + 计数 + 首次日志) | `impl/EventBus.hpp` L658 |
| 总线构造/析构(线程绑定、兜底清理) | `impl/EventBus.cpp` L9 / L20 |
| flush(唯一释放点、顺序契约) | `impl/EventBus.cpp` L42 |
| 派发(墓碑、限次认领、消费截断、异常归还) | `impl/EventBus.cpp` L146-L186 |
| 退订(派发中打标、防 ABA) | `impl/EventBus.cpp` L86 |
