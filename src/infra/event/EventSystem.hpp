// EventSystem.hpp — 按名管理的事件总线注册中心。
//
// 管理两类总线:
//   SingleThreadEventBus  单线程内部总线(gameplay 等单线程上下文)
//   ThreadSafeEventBus    带跨线程 inbox 的多线程总线
//
// 语义:
//   create*  = 存在即返回,不存在则注册后返回(get-or-create);
//   register* = 与 create* 等价,注册已存在的名字为 no-op;
//   get*ByName = 查找,不存在时 Debug 断言(契约:调用前必须已创建);
//   unregister* = 移除并释放总线。契约:该总线全部 SubscriptionHandle
//                 必须先于 unregister 析构。
//
// 线程安全:全部入口内部加锁(注册表操作是冷路径);总线本身仍遵守各自的
// owner 线程契约(见 EventBus.hpp)。
//
// Created by Lzorn on 2026/12/5.

#ifndef PICTOR_EVENTSYSTEM_HPP
#define PICTOR_EVENTSYSTEM_HPP

#include <memory>
#include <mutex>
#include <string_view>

#include <infra/event/EventBus.hpp>
#include <infra/memory/MemoryAllocator.hpp>

namespace pictor::infra {

class EventSystem {
public:
    static EventSystem& self() noexcept {
        static EventSystem EventSystemInstance;
        return EventSystemInstance;
    }

    // 存在即返回,不存在则注册后返回。
    static SingleThreadEventBus& createSingleThreadEventBus(std::string_view BusName) noexcept;
    static ThreadSafeEventBus& createThreadSafeEventBus(std::string_view BusName) noexcept;

    // 查找已注册总线;不存在时 Debug 断言(Release: 未定义行为,契约)。
    static SingleThreadEventBus& getSingleThreadEventBusByName(std::string_view BusName) noexcept;
    static ThreadSafeEventBus& getThreadSafeEventBusByName(std::string_view BusName) noexcept;

    // 注册(已存在为 no-op);与 create* 等价,便于对称表达意图。
    static void registerSingleThreadEventBus(std::string_view BusName) noexcept;
    static void registerThreadSafeEventBus(std::string_view BusName) noexcept;

    // 移除并释放总线;不存在为 no-op。
    static void unregisterSingleThreadEventBus(std::string_view BusName) noexcept;
    static void unregisterThreadSafeEventBus(std::string_view BusName) noexcept;

private:
    EventSystem()                               = default;
    ~EventSystem()                              = default;
    EventSystem(const EventSystem&)             = delete;
    EventSystem(EventSystem&&)                  = delete;
    EventSystem& operator=(const EventSystem&)  = delete;
    EventSystem& operator=(EventSystem&&)       = delete;

    // 总线不可移动(内含原子/MPMC),以 unique_ptr 持有,引用稳定。
    using SingleBusVec =
        std::vector<std::unique_ptr<SingleThreadEventBus>,
                    EngineAllocator<std::unique_ptr<SingleThreadEventBus>>>;
    using ThreadBusVec =
        std::vector<std::unique_ptr<ThreadSafeEventBus>,
                    EngineAllocator<std::unique_ptr<ThreadSafeEventBus>>>;

    static SingleBusVec& singleBuses();
    static ThreadBusVec& threadBuses();
    static std::mutex& mutex();
};

} // namespace pictor::infra

#endif // PICTOR_EVENTSYSTEM_HPP
