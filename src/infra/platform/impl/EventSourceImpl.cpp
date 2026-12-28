// EventSourceImpl.cpp — 事件源前端实现: 泵驱动 + 显示器对账 + 队列输出.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

EventSourceImpl::EventSourceImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

void EventSourceImpl::pump(EPumpPolicy Policy) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "pump: 平台未初始化");
        return;
    }
    // 1) 驱动后端原生消息泵(桌面); 移动端为空操作(事件由回调推入)
    Owner.backend()->pumpNativeEvents(Policy, WaitTimeoutMicroseconds);
    // 2) 显示器对账: 后端拓扑版本号变化时发出增删改事件
    Owner.monitorManager().reconcile(false);
    // 3) 字体库对账: 后端字体库版本号变化时发出 FontDatabaseChanged 事件
    Owner.fontManager().reconcile();
}

void EventSourceImpl::setWaitTimeout(uint64_t Microseconds) noexcept {
    WaitTimeoutMicroseconds = Microseconds;
}

std::span<PlatformEvent const> EventSourceImpl::drain() noexcept {
    auto Events = Owner.queue().drain(FilterMask);
    // 转投总线(方案 B 双段模型): 过滤与优先级分带已在队列侧完成, 订阅者
    // 只见未被过滤的事件; emitDeferred 不调用任何人, flushAll 才放出.
    if (PlatformEventBus *Bus = Owner.eventBus(); Bus != nullptr) {
        Bus->fanout(Events);
    }
    return Events;
}

bool EventSourceImpl::post(PlatformEvent Event) noexcept {
    return Owner.post(std::move(Event));
}

void EventSourceImpl::setEventFilter(uint64_t Mask) noexcept {
    FilterMask = Mask;
}

uint64_t EventSourceImpl::getEventFilter() const noexcept {
    return FilterMask;
}

EventSourceStats EventSourceImpl::getStats() const noexcept {
    return Owner.queue().stats();
}

PlatformError const& EventSourceImpl::lastError() const noexcept {
    return LastError;
}

void EventSourceImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
