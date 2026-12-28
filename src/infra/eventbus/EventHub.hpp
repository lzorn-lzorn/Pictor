// EventHub.hpp — 解耦角色化事件总线的公共入口:总线注册中心 + 能力句柄。
//
// 五个解耦原语, 各自独立时序:
//   ① 创建总线     EventHub::createBus —— 空信道, 不订阅、不发布、不知道任何事件;
//   ② 事件类型     全局(C++ 类型 + 稠密索引), 与总线无关(见 Event.hpp);
//   ③ 声明事件     BusOwner::registerEvent —— 建槽位 + 事件池, 声明者自动获得
//                  发布 + 监听两种资格, 并直接获得发布能力(PublishHandle);
//   ④ 注册资格     BusOwner::grantPublisher / BusView::subscribe(订阅即注册监听者);
//   ⑤ 挂接回调     BusView::subscribe 族 —— 角色是资格, 回调是行为, 可后挂可摘。
//
// 权限模型(两层):
//   总线级 —— createBus 返回唯一所有权句柄 BusOwner(可内部共享);其他模块只能
//            acquireBusView 取得只读视图。视图上不存在 registerEvent / grantPublisher
//            / emit 入口, 因此"引擎只能监听系统总线、不能往系统总线加东西或发事件"
//            由类型形状保证, 而非约定。
//   事件级 —— 每个已声明事件维护角色表 {Publishers, Listeners}(运行时数据,
//            可内省/撤销):emit 要求发布资格, subscribe 自动注册监听资格;
//            可中断事件的消费权随发布资格(纯监听者回调恒为 const E&)。
//
// 线程契约: 总线创建时绑定创建线程(owner 线程),注册/订阅/发布/flush 均须在
// owner 线程执行(Debug 断言);仅 ThreadSafe 总线的 pushInbox 可跨线程投递。
// Hub 注册表自身加锁(冷路径),flushAll 由引擎主循环调用。
//
// Created by Lzorn on 2026/12/28.

#ifndef PICTOR_EVENTHUB_HPP
#define PICTOR_EVENTHUB_HPP

#include <cassert>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <infra/eventbus/Event.hpp>
#include <infra/logger/Logger.hpp>
#include <infra/memory/MemoryAllocator.hpp>

DECLARE_LOG_CATEGORY(LogEventBus, "#5C9CC6");

namespace infra {

// 总线核心为内部实现(infra::eventbus::Bus),公共头仅前向声明, 具体定义见
// infra/eventbus/impl/EventBus.hpp(本文件末尾包含, 以提供句柄模板定义)。
namespace eventbus {
class Bus;
}

// ---- 模块身份:注册中心发放的稠密 token(名字仅注册中心持有,热路径零负担) ----
struct ModuleId {
    uint32_t Index = EmptyNodeIndex;   // EmptyNodeIndex = 未注册哨兵

    friend constexpr bool operator==(ModuleId, ModuleId) = default;
};

// ---- 事件角色:每个 (总线, 事件) 槽位上的资格,两 bit ----
enum class EEventRole : uint8_t {
    None      = 0,
    Publisher = 1,
    Listener  = 2,
    Owner     = 3,   // Publisher | Listener
};

// ---- 总线创建选项 ----
struct BusOptions {
    bool     ThreadSafe       = false;  // true: 附带跨线程 inbox(pushInbox 可用)
    uint32_t DeferredCapacity = 4096;   // 延迟环容量(向上取整到 2 的幂,下限 16)
    uint32_t TypeCapacity     = 128;    // 槽位表初始容量(按需自动增长)
};

// ---- 事件池选项(registerEvent 时生效) ----
struct PoolOptions {
    uint32_t InitialChunks = 0;   // 预分配的池块数(每块 8 槽, 仅超大事件使用)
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
    uint64_t DeclaredEvents     = 0;
    uint64_t GrantedPublishers  = 0;
    uint64_t RevokedPublishers  = 0;
};

// ---- 内省输出:事件级调试条目与总线调试快照 ----
struct EventDebugEntry {
    std::string EventName;
    std::vector<std::string, EngineAllocator<std::string>> PublisherNames;  // 谁能发
    std::vector<std::string, EngineAllocator<std::string>> ListenerNames;   // 谁在听
    uint32_t CallbackCount  = 0;   // 存活回调数(不含墓碑)
    uint32_t PoolSlotsInUse = 0;   // 超大池在用槽位
};

struct BusDebugInfo {
    std::string Tag;
    std::vector<EventDebugEntry, EngineAllocator<EventDebugEntry>> Events;
};

// ---- 编译期约束辅助(句柄层用) ----
// 成员函数签名: void(const E&),或可中断事件的 void(const E&, bool&)。
template <class E, class... A>
concept EventMemberSignature =
    std::is_same_v<std::tuple<A...>, std::tuple<const E&>> ||
    (InterruptibleEvent<E> && std::is_same_v<std::tuple<A...>, std::tuple<const E&, bool&>>);

// 泛型回调: 不可中断事件须可调用 (const E&);
//           可中断事件须可调用 (const E&) 或 (const E&, bool&)(后者为可消费形态)。
template <class E, class Callable>
concept EventCallableMatches =
    std::is_invocable_v<Callable&, const E&> ||
    (InterruptibleEvent<E> && std::is_invocable_v<Callable&, const E&, bool&>);

// ---- 订阅句柄:RAII、可拷贝(副本共享同一订阅,任一 reset 生效) ----
// 单一类型,所有总线共用:Control 把总线指针与退订操作类型擦除,
// 构造时只存 void* Bus + 退订函数指针(每总线类型一个静态蹦床)。
class SubscriptionHandle {
public:
    SubscriptionHandle() = default;
    SubscriptionHandle(void* BusPtr, void (*UnsubscribeFn)(void*, uint32_t, uint32_t),
                       uint32_t Node, uint32_t Generation);

    // 幂等退订;析构(最后一副本消亡)自动退订。契约:在总线 owner 线程上执行。
    void reset() noexcept;
    ~SubscriptionHandle() = default;  // 共享控制块析构时自动退订

    // 是否仍持有有效订阅(未退订)。
    [[nodiscard]] bool isActive() const noexcept;

private:
    struct Control {
        void* BusPtr;
        void (*UnsubscribeFn)(void*, uint32_t, uint32_t);
        uint32_t Node;
        uint32_t Generation;
        bool     Active = true;
        Control(void* InBusPtr, void (*InFn)(void*, uint32_t, uint32_t),
                uint32_t InNode, uint32_t InGeneration)
            : BusPtr(InBusPtr), UnsubscribeFn(InFn), Node(InNode), Generation(InGeneration) {}
        ~Control();
    };
    std::shared_ptr<Control> Control_;
};

// ---- 发布能力:grantPublisher / registerEvent 发放;可拷贝(副本共享同一能力) ----
// 持有即具备 emit 入口;撤销资格后旧句柄在 Debug 构建被断言拦截。
template <Event E>
class PublishHandle {
public:
    PublishHandle() = default;

    // 立即同步扇出(函数调用语义;仅 owner 线程;无订阅者零成本返回)。
    template <class... A>
    void emit(A&&... Args);

    // 延迟:写入定长 SPSC 环,不调用任何人,flush 时才放出(仅 owner 线程)。
    template <class... A>
    void emitDeferred(A&&... Args);

    // 跨线程投递(仅 ThreadSafe 总线,任意线程;满则按溢出策略丢弃)。
    template <class... A>
    void pushInbox(A&&... Args);

    // 发布资格归属的模块。
    [[nodiscard]] ModuleId owner() const noexcept { return M; }

    [[nodiscard]] bool isValid() const noexcept { return B != nullptr; }

private:
    friend class BusOwner;
    friend class eventbus::Bus;   // 总线内部构造发布能力(声明/授予路径)
    PublishHandle(eventbus::Bus* InBus, ModuleId InModule) : B(InBus), M(InModule) {}

    eventbus::Bus* B = nullptr;
    ModuleId M;
};

class BusView;

// ---- 总线所有权句柄:仅 EventHub::createBus 构造(创建者持有,可内部共享) ----
class BusOwner {
public:
    BusOwner() = default;

    /**
     * @brief 声明事件在该总线流动:建槽位 + 事件池;声明者自动获得发布与监听
     *        两种资格, 并直接获得发布能力("注册即自动订阅 + 自动成为发布者")。
     * @tparam E 事件类型; 满足 Event concept
     * @param Declarer 声明(拥有)该事件的模块; 须已 registerModule
     * @param Pool 事件池选项; 仅超大事件(>96B)使用
     * @return 发布能力句柄
     * @note 仅总线 owner 线程; 重复声明 Debug 断言(Release 幂等返回)。
     */
    template <Event E>
    PublishHandle<E> registerEvent(ModuleId Declarer, PoolOptions const& Pool = {});

    /**
     * @brief 授予发布资格:入 Publisher 角色表 + 发放发布能力(唯一发布入口)。
     * @tparam E 事件类型; 须已在本总线声明
     * @param M 被授予模块; 须已 registerModule
     * @return 发布能力句柄
     * @note 仅总线 owner 线程; 重复授予幂等(角色表去重)。
     */
    template <Event E>
    PublishHandle<E> grantPublisher(ModuleId M);

    /**
     * @brief 撤销发布资格:移出 Publisher 角色表。
     * @tparam E 事件类型; 须已在本总线声明
     * @param M 被撤销模块
     * @note 撤销后旧 PublishHandle 失效(Debug 断言;Release 为契约)。
     */
    template <Event E>
    void revokePublisher(ModuleId M);

    /**
     * @brief 撤销监听资格:移出 Listener 角色表。
     * @tparam E 事件类型; 须已在本总线声明
     * @param M 被撤销模块
     * @note 已挂回调仍归 SubscriptionHandle 管理;资格变更对下一次挂接生效。
     */
    template <Event E>
    void revokeListener(ModuleId M);

    /**
     * @brief 移除事件声明:销毁槽位与事件池。
     * @tparam E 事件类型
     * @note 契约:该事件全部 SubscriptionHandle 与 PublishHandle 必须先析构
     *       (Debug 断言槽位无存活回调)。
     */
    template <Event E>
    void unregisterEvent();

    /**
     * @brief 排空本总线(inbox → 延迟环到水位线 → 清扫墓碑)。
     * @return 本轮派发的事件数
     * @note 仅总线 owner 线程, 且不得在派发回调中调用。
     */
    [[nodiscard]] uint32_t flush();

    // 取得本总线的只读视图(owner 也可订阅)。
    [[nodiscard]] BusView view() const;

    [[nodiscard]] bool isValid() const noexcept { return B != nullptr; }
    [[nodiscard]] std::string_view name() const noexcept;

private:
    friend class EventHub;
    explicit BusOwner(eventbus::Bus* InBus) : B(InBus) {}

    eventbus::Bus* B = nullptr;
};

// ---- 总线只读视图:任何模块可申请;无注册/授予/发布入口(单向性的结构保证) ----
class BusView {
public:
    BusView() = default;

    // ---- 订阅即注册:入 Listener 角色表 + 挂回调 ----
    // 回调签名: 不可中断事件 void(const E&);
    //           可中断事件 纯观察 void(const E&) 或 可消费 void(const E&, bool&)
    //           (可消费形态要求模块具备发布资格,Debug 断言)。

    // 自由函数(纯观察,任意事件)。
    template <Event E>
    SubscriptionHandle subscribe(ModuleId M, void (*Fn)(const E&));

    // 自由函数(可中断事件的可消费形态)。
    template <Event E>
        requires InterruptibleEvent<E>
    SubscriptionHandle subscribe(ModuleId M, void (*Fn)(const E&, bool&));

    // 成员函数(非 const 对象)。
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribe(ModuleId M, R (C::*Pm)(A...), C* Obj);

    // 成员函数(const 对象)。
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribe(ModuleId M, R (C::*Pm)(A...) const, const C* Obj);

    // 捕获 lambda / 仿函数(订阅时分配一次 thunk,冷路径)。
    template <Event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
    SubscriptionHandle subscribe(ModuleId M, Callable&& Cb);

    // ---- 一次性订阅:实际被调用一次后自动退订(subscribeFor 的 N=1) ----
    template <Event E>
    SubscriptionHandle subscribeOnce(ModuleId M, void (*Fn)(const E&));
    template <Event E>
        requires InterruptibleEvent<E>
    SubscriptionHandle subscribeOnce(ModuleId M, void (*Fn)(const E&, bool&));
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribeOnce(ModuleId M, R (C::*Pm)(A...), C* Obj);
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribeOnce(ModuleId M, R (C::*Pm)(A...) const, const C* Obj);
    template <Event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
    SubscriptionHandle subscribeOnce(ModuleId M, Callable&& Cb);

    // ---- 前 N 次订阅(subscribeOnce 的泛化;Times ≥ 1,Debug 断言) ----
    template <Event E>
    SubscriptionHandle subscribeFor(ModuleId M, uint32_t Times, void (*Fn)(const E&));
    template <Event E>
        requires InterruptibleEvent<E>
    SubscriptionHandle subscribeFor(ModuleId M, uint32_t Times, void (*Fn)(const E&, bool&));
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribeFor(ModuleId M, uint32_t Times, R (C::*Pm)(A...), C* Obj);
    template <Event E, class C, class R, class... A>
        requires EventMemberSignature<E, A...>
    SubscriptionHandle subscribeFor(ModuleId M, uint32_t Times, R (C::*Pm)(A...) const, const C* Obj);
    template <Event E, class Callable>
        requires (!std::is_pointer_v<std::decay_t<Callable>> && EventCallableMatches<E, Callable>)
    SubscriptionHandle subscribeFor(ModuleId M, uint32_t Times, Callable&& Cb);

    // 注意:BusView 没有 emit / emitDeferred / pushInbox / registerEvent / grantPublisher。
    // 单向性由类型形状保证。

    [[nodiscard]] bool isValid() const noexcept { return B != nullptr; }
    [[nodiscard]] std::string_view name() const noexcept;

private:
    friend class EventHub;
    friend class BusOwner;
    explicit BusView(eventbus::Bus* InBus) : B(InBus) {}

    eventbus::Bus* B = nullptr;
};

// ---- 总线注册中心(唯一实例) ----
class EventHub {
public:
    static EventHub& self() noexcept;

    /**
     * @brief 注册模块,获得稠密模块 token(一切资格注册的主体)。
     * @param Name 模块名(调试/内省显示用;建议全局唯一)
     * @return 模块身份
     * @note 任意线程(注册表加锁);初始化期完成。
     */
    [[nodiscard]] ModuleId registerModule(std::string_view Name);

    /**
     * @brief 创建总线(get-or-create):存在即返回所有权,不存在则注册后返回。
     * @param Tag 总线标记(查找键,内省/日志显示用)
     * @param Options 总线选项(线程安全开关、容量)
     * @return 总线所有权句柄(仅创建者可内部共享)
     * @note 任意线程;总线 owner 线程 = 首次创建调用所在线程,线程契约自此生效。
     */
    [[nodiscard]] BusOwner createBus(std::string_view Tag, BusOptions const& Options = {});

    /**
     * @brief 取得已注册总线的只读视图。
     * @param Tag 总线标记
     * @return 总线视图;总线不存在时 Debug 断言(Release 返回空视图,契约)
     * @note 任意线程;视图无发布/声明/授予入口。
     */
    [[nodiscard]] BusView acquireBusView(std::string_view Tag);

    /**
     * @brief 移除并释放总线;不存在为 no-op。
     * @param Tag 总线标记
     * @return 是否移除成功
     * @note 契约:该总线全部 SubscriptionHandle / PublishHandle / BusOwner /
     *       BusView 必须先析构;总线析构兜底排空延迟环与 inbox。
     */
    bool removeBus(std::string_view Tag) noexcept;

    /**
     * @brief 唯一释放点:按总线创建顺序确定性排空全部总线。
     * @return 本轮派发的事件总数
     * @note 引擎主循环调用;要求全部总线 owner 线程为当前线程(默认初始化
     *       阶段全部在主线程创建)。flush 回调内可重入注册 API(注册表
     *       递归锁);跨线程并发 createBus/removeBus 为契约违反。
     */
    [[nodiscard]] uint32_t flushAll();

    /**
     * @brief 内省:导出指定总线的角色表与池水位(调试面板/日志用)。
     * @param Tag 总线标记
     * @return 总线调试快照(事件名、发布者、监听者、回调数、池在用槽位)
     */
    [[nodiscard]] BusDebugInfo dump(std::string_view Tag);

    // 内部接口(供句柄层 Debug 校验;对外亦可用作自省查询)。
    [[nodiscard]] bool knowsModule(ModuleId M) const;
    [[nodiscard]] std::string_view findModuleName(ModuleId M) const;

    EventHub(EventHub const&)            = delete;
    EventHub& operator=(EventHub const&) = delete;
    EventHub(EventHub&&)                 = delete;
    EventHub& operator=(EventHub&&)      = delete;

private:
    EventHub()  = default;
    ~EventHub() = default;

    struct ModuleEntry {
        std::string Name;
    };

    // 总线不可移动(内含原子/MPMC/自引用),以分配器管线分配的 unique_ptr 持有。
    struct BusDeleter {
        void operator()(eventbus::Bus* BusPtr) const noexcept;
    };

    using ModuleVec = std::vector<ModuleEntry, EngineAllocator<ModuleEntry>>;
    using BusPtr    = std::unique_ptr<eventbus::Bus, BusDeleter>;
    using BusVec    = std::vector<BusPtr, EngineAllocator<BusPtr>>;

    mutable std::recursive_mutex RegistryMutex;   // 递归:flush 回调内同线程重入注册
    ModuleVec Modules;
    BusVec    Buses;                              // 追加顺序 = flushAll 顺序
};

// 句柄层公共校验:模块未注册即触发 Debug 断言。
inline void assertModuleRegistered(ModuleId M) {
    assert(EventHub::self().knowsModule(M) &&
           "EventBus: 模块未注册(请先 EventHub::registerModule)");
}

} // namespace infra

// 句柄模板成员依赖总线完整定义,由内部头提供(置于公共头末尾,保证
// 无论从哪个头入手, 句柄的全部定义对使用者可见)。
#include <infra/eventbus/impl/EventBus.hpp>

#endif // PICTOR_EVENTHUB_HPP
