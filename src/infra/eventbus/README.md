使用示例

```cpp
#include <infra/eventbus/EventHub.hpp>

using namespace infra;

// ---- ① 定义事件(满足 event concept: nothrow 移动 / 非多态 / alignof≤16 / ≤1024B) ----
struct ActorSpawned {
    uint64_t EntityId = 0;
};
struct InputClaimed {                       // 可中断事件: 声明 IsInterruptible = true
    static constexpr bool IsInterruptible = true;
    uint32_t KeyCode = 0;
};

// ---- ② 注册模块(一切资格的主体, 任意线程, 初始化期完成) ----
auto& Hub      = infra::EventHub::self();
ModuleId GameMod = Hub.registerModule("Game.Logic");
ModuleId UIMod   = Hub.registerModule("UI.Router");

// ---- ③ 创建总线(get-or-create; owner 线程 = 首次创建线程, 线程契约自此生效) ----
BusOwner Gameplay = Hub.createBus("Gameplay", BusOptions{
    .ThreadSafe       = false,   // 需要跨线程 pushInbox 才开
    .DeferredCapacity = 4096,
});

// ---- ④ 添加事件: 声明者自动获得发布 + 监听资格, 直接拿到发布能力 ----
auto SpawnPub = Gameplay.registerEvent<ActorSpawned>(GameMod);

// ---- ⑤ 注册发布: 给其他模块发布资格(唯一发布入口) ----
auto UISpawnPub = Gameplay.grantPublisher<ActorSpawned>(UIMod);

// ---- ⑥ 注册监听(订阅即注册监听资格; 任何模块经 BusView) ----
BusView View = Hub.acquireBusView("Gameplay");     // 或 Gameplay.view()
auto H = View.subscribe<ActorSpawned>(UIMod, [](ActorSpawned const& E) { /* ... */ });

// 可中断事件的可消费形态(要求发布资格 —— 先 grantPublisher):
View.subscribe<InputClaimed>(UIMod, [](InputClaimed const& E, bool& Consumed) {
    Consumed = true;   // 置位即截断后续扇出
});

// ---- ⑦ 发布 ----
SpawnPub.emit(EntityId);          // 立即同步扇出(owner 线程; 无订阅者零成本)
SpawnPub.emitDeferred(EntityId);  // 压延迟环, flush 才派发(回调里发事件用它)
SpawnPub.pushInbox(EntityId);     // 跨线程(仅 ThreadSafe 总线)

// ---- ⑧ 释放与清理 ----
Hub.flushAll();                             // 唯一释放点, 主循环帧末(或 Gameplay.flush())
H.reset();                                  // 退订(幂等; 析构自动退订)
Gameplay.revokePublisher<ActorSpawned>(UIMod);
Gameplay.unregisterEvent<ActorSpawned>();   // 契约: 全部句柄先析构
Hub.removeBus("Gameplay");                  // 契约: 全部句柄先析构
```