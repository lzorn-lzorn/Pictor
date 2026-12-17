// EventQueue.cpp — 平台事件队列实现.

#include <infra/platform/impl/EventQueue.hpp>

#include <algorithm>
#include <chrono>

namespace infra::platform {

namespace {

/// @brief 单调时钟当前微秒(与墙上时钟无关).
[[nodiscard]] EventStamp monotonicMicroseconds() noexcept {
    auto const Now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<EventStamp>(
        std::chrono::duration_cast<std::chrono::microseconds>(Now).count());
}

/// @brief 事件是否通过过滤掩码.
[[nodiscard]] bool passesFilter(uint64_t Mask, PlatformEvent const& Event) noexcept {
    return (Mask >> static_cast<uint16_t>(Event.Type)) & 1u;
}

} // namespace

bool EventQueue::post(PlatformEvent Event) noexcept {
    Event.Stamp = monotonicMicroseconds();
    Event.Seq   = SeqCounter.fetch_add(1, std::memory_order_relaxed);
    if (!Queue.tryPush(Event)) {
        Dropped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    Posted.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::span<PlatformEvent const> EventQueue::drain(uint64_t FilterMask) noexcept {
    if (Staging.size() < QueueCapacity) {
        Staging.resize(QueueCapacity);
    }
    size_t const Count = Queue.tryPopBulk(Staging.data(), QueueCapacity);
    Drained += Count;

    auto Begin = Staging.begin();
    auto End   = Begin + static_cast<ptrdiff_t>(Count);

    // 1) 过滤: 掩码为 0 的事件类型后置(稳定, 保序)
    End = std::stable_partition(Begin, End,
        [FilterMask](PlatformEvent const& Event) { return passesFilter(FilterMask, Event); });

    // 2) 优先级分带: 依次把 band 0/1/2/3 稳定前置, 最终整体有序
    auto BandBegin = Begin;
    for (uint8_t Band = 0; Band < 4; ++Band) {
        BandBegin = std::stable_partition(BandBegin, End,
            [Band](PlatformEvent const& Event) { return eventPriorityBand(Event.Type) == Band; });
    }

    return {Staging.data(), static_cast<size_t>(End - Begin)};
}

EventSourceStats EventQueue::stats() const noexcept {
    EventSourceStats Result;
    Result.Posted  = Posted.load(std::memory_order_relaxed);
    Result.Dropped = Dropped.load(std::memory_order_relaxed);
    Result.Drained = Drained;
    return Result;
}

void EventQueue::clear() noexcept {
    if (Staging.size() < QueueCapacity) {
        Staging.resize(QueueCapacity);
    }
    Drained += Queue.tryPopBulk(Staging.data(), QueueCapacity);
}

} // namespace infra::platform
