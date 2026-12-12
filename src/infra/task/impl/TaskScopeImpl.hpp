#pragma once
// ============================================================================
// TaskScopeImpl.hpp — TaskScope / parallelFor 内部实现
// ============================================================================
//
// 内部实现(命名空间 infra::task): 作用域共享状态、join 等待器、
// 失败记录与 ParallelFor 的单次迭代分派. 由公开头 TaskScope.hpp 引入.

#include <atomic>
#include <coroutine>
#include <expected>
#include <memory>
#include <mutex>
#include <type_traits>

#include <infra/task/Task.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>
#include <infra/task/impl/TaskImpl.hpp>

namespace infra::task {

/**
 * @brief Task 值类型萃取(供概念约束).
 */
template <typename T> struct TaskTraits;
template <typename T> struct TaskTraits<infra::Task<T>> {
    using Value = T;
};

/**
 * @brief 概念: 可 spawn 的任务生产者(返回 Task<std::expected<void, TaskError>>).
 */
template <typename F>
concept CSpawnableTaskProducer =
    std::invocable<F> &&
    requires { typename TaskTraits<std::invoke_result_t<F>>::Value; } &&
    std::same_as<typename TaskTraits<std::invoke_result_t<F>>::Value,
                 std::expected<void, infra::TaskError>>;

/**
 * @brief join 认领哨兵句柄: JoinContinuation 槽的"join 已抢到自恢复权"标记.
 * @note 与 getDoneSentinelHandle(完成事件已记录)同属不可达地址的哨兵值,
 *       永不与真实协程句柄相撞.
 */
[[nodiscard]] inline std::coroutine_handle<> getJoinClaimedHandle() noexcept {
    return std::coroutine_handle<>::from_address(reinterpret_cast<void*>(static_cast<uintptr_t>(2)));
}

/**
 * @brief 作用域共享状态(子任务持有 shared_ptr, 晚完成安全).
 * @note JoinContinuation 槽位状态机(见 ScopeJoinAwaiter):
 *       nullptr / Caller / DoneSentinel / Claimed, 全部经 acq_rel 原子访问.
 */
struct TaskScopeState {
    std::atomic<int32_t> Pending{0};
    std::atomic<bool> Failed{false};
    std::atomic<std::coroutine_handle<>> JoinContinuation{nullptr};
    std::stop_source Stop;
    infra::TaskError FirstError;
    std::mutex ErrorMutex;
};

/**
 * @brief join 等待器: 挂起至全部子任务完成(唯一恢复者状态机).
 * @note JoinContinuation 槽位状态:
 *   * nullptr       未注册等待者;
 *   * Caller        join 已注册并挂起(完成端是唯一恢复者);
 *   * DoneSentinel  完成事件已记录(Pending 曾归零);
 *   * Claimed       join 已抢到自恢复权(完成端不得再恢复).
 * @note 唯一恢复者论证: 完成端只在 exchange 读到 Caller 时恢复; 而把 Caller
 *       写入槽位的那次 await_suspend 必然立即挂起返回, 绝不再走认领路径.
 *       自恢复只经 CAS(X→Claimed) 成功取得, 成功后槽位为 Claimed, 完成端
 *       读到 Claimed 不恢复 —— 两条恢复路径互斥, 不存在双恢复.
 * @note join 期间并发 spawn 的线性化: 认领 CAS(DoneSentinel→Claimed) 成功
 *       前 fetch_add 落位的 spawn, 其完成事件必被本轮消费(完成端恢复等待者,
 *       或 Pending 复核看到非零而重新注册); 认领后才落位的 spawn 线性化于
 *       join 返回之后, 其完成事件记录到槽位供下一次 join 消费.
 */
struct ScopeJoinAwaiter {
    TaskScopeState* State = nullptr;

    bool await_ready() const noexcept {
        return State->Pending.load(std::memory_order_acquire) == 0;
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> Caller) noexcept {
        for (;;) {
            std::coroutine_handle<> const Previous =
                State->JoinContinuation.load(std::memory_order_acquire);
            if (Previous == nullptr) {
                // 未注册: 注册本续体后挂起(完成端成为唯一恢复者)
                std::coroutine_handle<> Expected = nullptr;
                if (State->JoinContinuation.compare_exchange_strong(
                        Expected, Caller, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    return std::noop_coroutine();
                }
                continue;
            }
            if (Previous == getDoneSentinelHandle()) {
                // 完成事件早到(spawn 循环尚未结束时 Pending 瞬时归零): 重新
                // 注册等待下一次归零事件. 注册后必须复核 Pending —— 注册与
                // 复核之间计数再次归零时, 完成端不会再产生新事件, 若不收权
                // 将永久挂起.
                std::coroutine_handle<> Expected = getDoneSentinelHandle();
                if (State->JoinContinuation.compare_exchange_strong(
                        Expected, Caller, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    if (State->Pending.load(std::memory_order_acquire) == 0) {
                        // 注册期间计数归零: 把注册改判为认领, 成功即自恢复.
                        Expected = Caller;
                        if (State->JoinContinuation.compare_exchange_strong(
                                Expected, getJoinClaimedHandle(), std::memory_order_acq_rel,
                                std::memory_order_relaxed)) {
                            return Caller;   // 抢到自恢复权(唯一恢复者)
                        }
                        // CAS 失败: 并发完成端已取走 Caller 并将恢复本协程;
                        // 挂起等待该次恢复即可.
                    }
                    return std::noop_coroutine();
                }
                continue;
            }
            if (Previous == getJoinClaimedHandle()) {
                // 上一轮 join 自恢复后的遗留认领标记(其自恢复时 Pending 已
                // 为 0; 本轮有新 spawn 才会走到这里): 复位为注册.
                std::coroutine_handle<> Expected = getJoinClaimedHandle();
                if (State->JoinContinuation.compare_exchange_strong(
                        Expected, Caller, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    return std::noop_coroutine();
                }
                continue;
            }
            // Previous == Caller: 槽位被另一名等待者占用 —— 并发 join
            // 契约违反. 无异常构建同样终止, 绝不允许静默覆盖首个续体;
            // failContract 先落盘消息再终止.
            failContract("TaskScope::join 被并发调用(单消费者契约)");
        }
    }

    void await_resume() const noexcept {}
};

/**
 * @brief 记录首错并请求作用域取消.
 */
inline void doRecordScopeFailure(std::shared_ptr<TaskScopeState> const& State,
                                 infra::TaskError Error) {
    if (State->Failed.exchange(true, std::memory_order_acq_rel)) {
        return;   // 仅首错
    }
    {
        std::lock_guard Lock(State->ErrorMutex);
        State->FirstError = std::move(Error);
    }
    State->Stop.request_stop();
}

/**
 * @brief 子任务完成收尾: 末位完成者唤醒 join 续体.
 */
inline void doChildFinished(std::shared_ptr<TaskScopeState> const& State,
                            std::expected<void, infra::TaskError> Result) {
    if (!Result) {
        doRecordScopeFailure(State, Result.error());
    }
    if (State->Pending.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        // 完成事件唯一落位: 交换写入完成哨兵. 仅当槽位中确有已注册的等待者
        // (Caller)才恢复之; nullptr(未注册)与 Claimed(join 已自恢复)只记录
        // 事件不恢复 —— 配合 join 侧状态机保证唯一恢复者.
        std::coroutine_handle<> const Previous =
            State->JoinContinuation.exchange(getDoneSentinelHandle(), std::memory_order_acq_rel);
        if (Previous != nullptr && Previous != getDoneSentinelHandle() &&
            Previous != getJoinClaimedHandle()) {
            Previous.resume();
        }
    }
}

/**
 * @brief ParallelFor 单次迭代调用(按返回类型分派: void / expected).
 */
template <typename F>
[[nodiscard]] std::expected<void, infra::TaskError> invokeParallelItem(F& Func, size_t const Index) {
    if constexpr (std::is_void_v<std::invoke_result_t<F, size_t>>) {
        Func(Index);
        return {};
    } else {
        return Func(Index);
    }
}

} // namespace infra::task
