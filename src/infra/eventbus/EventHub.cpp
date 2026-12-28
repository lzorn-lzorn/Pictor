// EventHub.cpp — 总线注册中心:模块 / 总线注册表存储与实现。
//
// Created by Lzorn on 2026/12/28.

#include "EventHub.hpp"

#include <cstddef>
#include <new>

namespace infra {

void EventHub::BusDeleter::operator()(eventbus::Bus* BusPtr) const noexcept {
    if (BusPtr == nullptr) {
        return;
    }
    std::destroy_at(BusPtr);
    AllocatorFacade::deallocate(BusPtr, sizeof(eventbus::Bus), alignof(eventbus::Bus));
}

EventHub& EventHub::self() noexcept {
    static EventHub Hub;
    return Hub;
}

ModuleId EventHub::registerModule(std::string_view Name) {
    std::lock_guard Lock(RegistryMutex);
    assert(!Name.empty() && "EventHub::registerModule: 模块名不能为空");
    ModuleEntry Entry;
    Entry.Name = Name;
    Modules.push_back(std::move(Entry));
    return ModuleId{static_cast<uint32_t>(Modules.size() - 1)};
}

BusOwner EventHub::createBus(std::string_view Tag, BusOptions const& Options) {
    std::lock_guard Lock(RegistryMutex);
    assert(!Tag.empty() && "EventHub::createBus: 总线标记不能为空");
    for (size_t I = 0; I < Buses.size(); ++I) {
        if (Buses[I] && Buses[I]->name() == Tag) {
            return BusOwner(Buses[I].get());   // get-or-create
        }
    }
    void* Raw = AllocatorFacade::allocate(sizeof(eventbus::Bus), alignof(eventbus::Bus));
    eventbus::Bus* BusPtr = nullptr;
    PICTOR_TRY {
        BusPtr = std::construct_at(static_cast<eventbus::Bus*>(Raw), Tag, Options);
    }
    PICTOR_CATCH_ALL {
        AllocatorFacade::deallocate(Raw, sizeof(eventbus::Bus), alignof(eventbus::Bus));
        PICTOR_RETHROW;
    }
    Buses.emplace_back(BusPtr);   // 追加顺序 = flushAll 顺序
    LOG_DEBUG(LogEventBus, "EventBus[{}] 已创建(ThreadSafe={})", Tag, Options.ThreadSafe);
    return BusOwner(Buses.back().get());
}

BusView EventHub::acquireBusView(std::string_view Tag) {
    std::lock_guard Lock(RegistryMutex);
    for (size_t I = 0; I < Buses.size(); ++I) {
        if (Buses[I] && Buses[I]->name() == Tag) {
            return BusView(Buses[I].get());
        }
    }
    assert(false && "EventHub::acquireBusView: 总线未注册(请先 createBus)");
    return BusView();
}

bool EventHub::removeBus(std::string_view Tag) noexcept {
    std::lock_guard Lock(RegistryMutex);
    for (size_t I = 0; I < Buses.size(); ++I) {
        if (Buses[I] && Buses[I]->name() == Tag) {
            // 契约: 该总线全部句柄须先析构; 总线析构(经 BusDeleter)兜底排空
            // 延迟环与 inbox, 释放残余回调 thunk 与池化负载。
            Buses.erase(Buses.begin() + static_cast<ptrdiff_t>(I));
            return true;
        }
    }
    return false;
}

uint32_t EventHub::flushAll() {
    std::lock_guard Lock(RegistryMutex);
    uint32_t Total = 0;
    // 下标循环(非范围 for): flush 回调内同线程 createBus 可能使 Buses 扩容。
    for (size_t I = 0; I < Buses.size(); ++I) {
        if (Buses[I]) {
            Total += Buses[I]->doFlush();
        }
    }
    return Total;
}

BusDebugInfo EventHub::dump(std::string_view Tag) {
    std::lock_guard Lock(RegistryMutex);
    BusDebugInfo Info;
    for (size_t I = 0; I < Buses.size(); ++I) {
        if (!Buses[I] || Buses[I]->name() != Tag) {
            continue;
        }
        Info.Tag = Buses[I]->name();
        std::vector<eventbus::RawEventEntry, EngineAllocator<eventbus::RawEventEntry>> Raw;
        Buses[I]->doCollectDebugEntries(Raw);
        for (auto& Entry : Raw) {
            EventDebugEntry Out;
            Out.EventName      = std::move(Entry.EventName);
            Out.CallbackCount  = Entry.CallbackCount;
            Out.PoolSlotsInUse = Entry.PoolSlotsInUse;
            for (uint32_t Index : Entry.PublisherIndices) {
                Out.PublisherNames.emplace_back(findModuleName(ModuleId{Index}));
            }
            for (uint32_t Index : Entry.ListenerIndices) {
                Out.ListenerNames.emplace_back(findModuleName(ModuleId{Index}));
            }
            Info.Events.push_back(std::move(Out));
        }
        break;
    }
    return Info;
}

bool EventHub::knowsModule(ModuleId M) const {
    std::lock_guard Lock(RegistryMutex);
    return M.Index < Modules.size();
}

std::string_view EventHub::findModuleName(ModuleId M) const {
    std::lock_guard Lock(RegistryMutex);
    return M.Index < Modules.size() ? std::string_view(Modules[M.Index].Name)
                                    : std::string_view("?");
}

} // namespace infra
