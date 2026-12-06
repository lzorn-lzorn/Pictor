#pragma once
// ============================================================================
// TraceRing.hpp — 每线程定长无锁追踪环形缓冲
// ============================================================================
//
// 观测层热路径缓冲: 事件只做 relaxed/release 原子写, 不格式化、不分配、
// 不做 IO; 导出由外部(帧末 / 低优先级线程)批量消费.
//
// 契约:
//   * 单写者: push 仅由所属线程调用;
//   * 多读可: consume 可由任意线程尽力而为地消费(近似视图);
//   * 满时丢弃最旧事件(不阻塞).

#include <atomic>
#include <concepts>
#include <cstdint>
#include <utility>

#include <infra/common/Basic.hpp>

namespace pictor::infra::task {

/**
 * @brief 追踪事件类型.
 */
enum class ETraceEventKind : uint8_t {
    Begin   = 0,   // 任务开始执行
    End     = 1,   // 任务结束执行
    Steal   = 2,   // 窃取(成功)
    Park    = 3,   // worker 进入睡眠
    Unpark  = 4,   // worker 被唤醒
    Submit  = 5,   // 外部提交
    Suspend = 6,   // 协程挂起
    Resume  = 7,   // 协程恢复
    Cancel  = 8,   // 取消
};

/**
 * @brief 追踪事件(16 字节, 热路径零分配).
 */
struct TraceEvent {
    uint64_t         TimestampNs = 0;   // 纳秒时间戳(steady_clock)
    uint32_t         NodeIndex   = 0;   // 关联图节点下标(无则 0)
    uint16_t         RunId       = 0;   // 关联执行 id(无则 0)
    ETraceEventKind  Kind        = ETraceEventKind::Begin;
    uint8_t          SubKind     = 0;   // 子类型(如挂起原因), 语义由使用方定义
};
static_assert(sizeof(TraceEvent) == 16);

/**
 * @brief 每线程定长无锁追踪环形缓冲.
 * @tparam Capacity size_t  容量(2 的幂).
 */
template <size_t Capacity>
    requires (Capacity > 0 && (Capacity & (Capacity - 1)) == 0)
class TraceRing {
public:
    /**
     * @brief 写入一条事件(仅所属线程调用).
     * @param Event TraceEvent const&  事件.
     * @note 满时覆盖最旧事件; 热路径: 一次写入 + 一次 release 存储.
     */
    void push(TraceEvent const& Event) noexcept {
        uint32_t const Head = Head_.load(std::memory_order_relaxed);
        Buffer_[Head & (Capacity - 1)] = Event;
        Head_.store(Head + 1, std::memory_order_release);
    }

    /**
     * @brief 批量消费事件(尽力而为, 【单消费者】).
     * @tparam ConsumerFn 可调用对象, 接受 TraceEvent const&.
     * @param Consumer ConsumerFn&&  消费者.
     * @note 单消费者契约: 同一实例的 consume 不得并发调用(并发调用会重复
     *       消费/丢失进度, Tail_ 无并发保护); 与 push 的并发是安全的
     *       (近似视图, 消费期间新事件可能写入).
     * @note 环形缓冲满时覆盖最旧事件; 若写入端环绕速度超过消费端, 消费者
     *       正在读取的槽位可能被覆盖 —— 观测用途可接受, 精确审计请降低
     *       事件速率或增大容量.
     */
    template <typename ConsumerFn>
        requires std::invocable<ConsumerFn, TraceEvent const&>
    void consume(ConsumerFn&& Consumer) noexcept {
        uint32_t Tail = Tail_.load(std::memory_order_relaxed);
        uint32_t const Head = Head_.load(std::memory_order_acquire);
        while (Tail != Head) {
            Consumer(Buffer_[Tail & (Capacity - 1)]);
            ++Tail;
        }
        Tail_.store(Tail, std::memory_order_relaxed);
    }

    /**
     * @brief 丢弃全部未消费事件.
     */
    void clear() noexcept {
        Tail_.store(Head_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }

private:
    alignas(CacheLineSize) std::atomic<uint32_t> Head_{0};
    alignas(CacheLineSize) std::atomic<uint32_t> Tail_{0};
    TraceEvent Buffer_[Capacity];
};

} // namespace pictor::infra::task
