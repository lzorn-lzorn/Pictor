// EventQueue.hpp — 平台事件队列(内部): MPSC 投递 + 优先级分带输出.
//
// 多生产者单消费者: 后端翻译与任意线程 post 经 infra::MPMCQueue 入队,
// 主线程 drain 输出. drain 按事件优先级带(应用 > 窗口 > 输入 > 显示器/
// 设备)稳定排序, 保证系统事件绝不排在输入之后; 事件过滤掩码在 drain 时
// 生效(变更掩码无需重建队列).

#pragma once

#include <infra/containers/MPMCQueue.hpp>
#include <infra/platform/IEventSource.hpp>

#include <atomic>
#include <cstdint>
#include <span>
#include <vector>

namespace infra::platform {

/**
 * @brief 平台事件队列: 线程安全投递 + 主线程优先级分带输出.
 */
class EventQueue {
public:
    /// 队列容量(2 的幂, 与 MPMCQueue 契约一致).
    static constexpr size_t QueueCapacity = 4096;

    EventQueue() = default;

    /**
     * @brief 投递事件(任意线程): 填充 Stamp(单调微秒)与 Seq(全局递增).
     * @param Event 事件(负载原样入队)
     * @return 入队成功返回 true; 队列满丢弃返回 false.
     */
    [[nodiscard]] bool post(PlatformEvent Event) noexcept;

    /**
     * @brief 取出全部事件(主线程), 按优先级带有序输出(带内 FIFO).
     * @param FilterMask 过滤掩码(0 位对应的事件类型被丢弃)
     * @return 事件视图; 在下次 drain 前有效.
     */
    [[nodiscard]] std::span<PlatformEvent const> drain(uint64_t FilterMask) noexcept;

    /// @brief 统计快照.
    [[nodiscard]] EventSourceStats stats() const noexcept;

    /// @brief 清空队列(丢弃全部未消费事件; 关闭阶段使用).
    void clear() noexcept;

private:
    MPMCQueue<PlatformEvent, QueueCapacity> Queue;
    std::vector<PlatformEvent>              Staging;
    std::atomic<uint64_t>                   SeqCounter{0};
    std::atomic<uint64_t>                   Posted{0};
    std::atomic<uint64_t>                   Dropped{0};
    uint64_t                                Drained{0};
};

} // namespace infra::platform
