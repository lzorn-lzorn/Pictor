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
//   * 满时丢弃【新】事件(不覆盖读者在途槽位, 不阻塞; 见 push/consume 的
//     无数据竞争论证).

#include <atomic>
#include <concepts>
#include <cstdint>
#include <utility>

#include <infra/common/Basic.hpp>

namespace infra {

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
     * @note 满则丢弃【新】事件: 写槽前检查 Head - Tail < Capacity —— 生产者
     *       永远不写消费者在途槽位(消费者只读 [Tail, Head) 区间), 与
     *       consume 的并发无数据竞争. 热路径: 一次满检查 + 一次写入 +
     *       一次 release 存储.
     */
    void push(TraceEvent const& Event) noexcept {
        uint32_t const TmpHead = Head.load(std::memory_order_relaxed);
        // P1 修复: 尾标 acquire 读 —— 消费完成(release 写 Tail)被观察到后,
        // 槽位归还才构成 happens-before, 复用写与上一轮消费读无数据竞争.
        uint32_t const TmpTail = Tail.load(std::memory_order_acquire);
        if (TmpHead - TmpTail >= Capacity) {
            return;   // 满: 丢弃新事件(不覆盖最旧, 不触碰读者在途槽位)
        }
        Buffer[TmpHead & (Capacity - 1)] = Event;
        Head.store(TmpHead + 1, std::memory_order_release);
    }

    /**
     * @brief 批量消费事件(尽力而为, 【单消费者】).
     * @tparam ConsumerFn 可调用对象, 接受 TraceEvent const&.
     * @param Consumer ConsumerFn&&  消费者.
     * @note 单消费者契约: 同一实例的 consume 不得并发调用(并发调用会重复
     *       消费/丢失进度, Tail_ 无并发保护); 与 push 的并发是安全的:
     *       消费者先快照 Head(acquire), 只读 [Tail, Head) 区间; 生产者的
     *       满检查保证其写入目标恒在快照区间之外, 故不存在写读同槽竞争.
     *       快照之后写入的事件本轮不交付(近似视图, 下轮消费).
     */
    template <typename ConsumerFn>
        requires std::invocable<ConsumerFn, TraceEvent const&>
    void consume(ConsumerFn&& Consumer) noexcept {
        uint32_t TmpTail = Tail.load(std::memory_order_relaxed);
        uint32_t const TmpHead = Head.load(std::memory_order_acquire);
        while (TmpTail != TmpHead) {
            Consumer(Buffer[TmpTail & (Capacity - 1)]);
            ++TmpTail;
        }
        // P1 修复: release 发布消费进度 —— 生产者 acquire 观察到新尾标后
        // 才可安全复用槽位(与消费读构成 happens-before).
        Tail.store(TmpTail, std::memory_order_release);
    }

    /**
     * @brief 丢弃全部未消费事件.
     */
    void clear() noexcept {
        Tail.store(Head.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }

private:
    alignas(CacheLineSize) std::atomic<uint32_t> Head{0};
    alignas(CacheLineSize) std::atomic<uint32_t> Tail{0};
    TraceEvent Buffer[Capacity];
};

} // namespace infra
