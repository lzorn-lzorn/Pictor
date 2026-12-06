// EventSystem.cpp — 事件总线注册中心的静态存储与实现。
//
// Created by Lzorn on 2026/12/5.

#include "EventSystem.hpp"

#include <cassert>

namespace pictor::infra {

namespace {

// 查找:返回下标,不存在返回 -1。须在持有锁时调用。
template <class BusVec>
int64_t findByName(BusVec& Buses, std::string_view BusName) noexcept {
    for (int64_t I = 0; I < static_cast<int64_t>(Buses.size()); ++I) {
        if (Buses[static_cast<size_t>(I)] && Buses[static_cast<size_t>(I)]->name() == BusName) {
            return I;
        }
    }
    return -1;
}

// get-or-create:锁内查找,缺失则注册。
template <class Bus, class BusVec>
Bus& getOrCreate(BusVec& Buses, std::string_view BusName, std::mutex& Mutex) noexcept {
    std::lock_guard Lock(Mutex);
    const int64_t Idx = findByName(Buses, BusName);
    if (Idx >= 0) {
        return *Buses[static_cast<size_t>(Idx)];
    }
    Buses.push_back(std::make_unique<Bus>(BusConfig{std::string(BusName)}));
    return *Buses.back();
}

template <class BusVec>
bool unregister(BusVec& Buses, std::string_view BusName, std::mutex& Mutex) noexcept {
    std::lock_guard Lock(Mutex);
    const int64_t Idx = findByName(Buses, BusName);
    if (Idx >= 0) {
        // 契约:该总线全部 SubscriptionHandle 必须先于 unregister 析构;
        // 在此处释放总线内存(残留事件负载由总线析构清理)。
        Buses.erase(Buses.begin() + Idx);
        return true;
    }
    return false;
}

} // namespace

EventSystem::SingleBusVec& EventSystem::getSingleBuses() {
    static SingleBusVec Buses;
    return Buses;
}

EventSystem::ThreadBusVec& EventSystem::getThreadBuses() {
    static ThreadBusVec Buses;
    return Buses;
}

std::mutex& EventSystem::mutex() {
    static std::mutex Mutex;
    return Mutex;
}

SingleThreadEventBus& EventSystem::createSingleThreadEventBus(std::string_view BusName) noexcept {
    return getOrCreate<SingleThreadEventBus>(getSingleBuses(), BusName, mutex());
}

ThreadSafeEventBus& EventSystem::createThreadSafeEventBus(std::string_view BusName) noexcept {
    return getOrCreate<ThreadSafeEventBus>(getThreadBuses(), BusName, mutex());
}

SingleThreadEventBus& EventSystem::getSingleThreadEventBusByName(std::string_view BusName) noexcept {
    std::lock_guard Lock(mutex());
    const int64_t Idx = findByName(getSingleBuses(), BusName);
    assert(Idx >= 0 && "EventSystem::getSingleThreadEventBusByName: 总线未注册");
    return *getSingleBuses()[static_cast<size_t>(Idx)];
}

ThreadSafeEventBus& EventSystem::getThreadSafeEventBusByName(std::string_view BusName) noexcept {
    std::lock_guard Lock(mutex());
    const int64_t Idx = findByName(getThreadBuses(), BusName);
    assert(Idx >= 0 && "EventSystem::getThreadSafeEventBusByName: 总线未注册");
    return *getThreadBuses()[static_cast<size_t>(Idx)];
}

void EventSystem::registerSingleThreadEventBus(std::string_view BusName) noexcept {
    (void)createSingleThreadEventBus(BusName);
}

void EventSystem::registerThreadSafeEventBus(std::string_view BusName) noexcept {
    (void)createThreadSafeEventBus(BusName);
}

bool EventSystem::unregisterSingleThreadEventBus(std::string_view BusName) noexcept {
    return unregister(getSingleBuses(), BusName, mutex());
}

bool EventSystem::unregisterThreadSafeEventBus(std::string_view BusName) noexcept {
    return unregister(getThreadBuses(), BusName, mutex());
}

} // namespace pictor::infra
