#pragma once
// ============================================================================
// TaskScopeImpl.hpp — TaskScope / parallelFor 内部实现
// ============================================================================
//
// 内部实现(命名空间 pictor::infra::task): 作用域共享状态、join 等待器、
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

namespace pictor::infra::task {

/**
 * @brief Task 值类型萃取(供概念约束).
 */
template <typename T> struct TaskTraits;
template <typename T> struct TaskTraits<pictor::infra::Task<T>> {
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
                 std::expected<void, pictor::infra::TaskError>>;

/**
 * @brief 作用域共享状态(子任务持有 shared_ptr, 晚完成安全).
 */
struct TaskScopeState {
    std::atomic<int32_t> Pending{0};
    std::atomic<bool> Failed{false};
    std::atomic<std::coroutine_handle<>> JoinContinuation{nullptr};
    std::stop_source Stop;
    pictor::infra::TaskError FirstError;
    std::mutex ErrorMutex;
};

/**
 * @brief join 等待器: 挂起至全部子任务完成.
 * @note 完成事件可能"早到"(spawn 循环尚未结束前 Pending 瞬时归零, 事件先行
 *       落位为完成哨兵), 因此哨兵路径必须复核 Pending 是否确已归零:
 *       未归零则保持注册(本次 exchange 已把续体重写回槽位), 等待下一次
 *       归零事件; 确已归零才自恢复.
 */
struct ScopeJoinAwaiter {
    TaskScopeState* State = nullptr;

    bool await_ready() const noexcept {
        return State->Pending.load(std::memory_order_acquire) == 0;
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> Caller) noexcept {
        std::coroutine_handle<> const Previous =
            State->JoinContinuation.exchange(Caller, std::memory_order_acq_rel);
        if (Previous == getDoneSentinelHandle()) {
            if (State->Pending.load(std::memory_order_acquire) == 0) {
                return Caller;   // 事件错过且确已归零: 自我恢复
            }
            return std::noop_coroutine();   // 归零后又增长: 保持注册, 等下一次事件
        }
        if (Previous != nullptr) {
            // 契约违反: 同一作用域被并发 join(单消费者). 无异常构建同样终止,
            // 绝不允许静默覆盖首个续体; failContract 先落盘消息再终止.
            failContract("TaskScope::join 被并发调用(单消费者契约)");
        }
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

/**
 * @brief 记录首错并请求作用域取消.
 */
inline void doRecordScopeFailure(std::shared_ptr<TaskScopeState> const& State,
                                 pictor::infra::TaskError Error) {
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
                            std::expected<void, pictor::infra::TaskError> Result) {
    if (!Result) {
        doRecordScopeFailure(State, Result.error());
    }
    if (State->Pending.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::coroutine_handle<> const Continuation =
            State->JoinContinuation.exchange(getDoneSentinelHandle(), std::memory_order_acq_rel);
        if (Continuation != nullptr && Continuation != getDoneSentinelHandle()) {
            Continuation.resume();
        }
    }
}

/**
 * @brief ParallelFor 单次迭代调用(按返回类型分派: void / expected).
 */
template <typename F>
[[nodiscard]] std::expected<void, pictor::infra::TaskError> invokeParallelItem(F& Func, size_t const Index) {
    if constexpr (std::is_void_v<std::invoke_result_t<F, size_t>>) {
        Func(Index);
        return {};
    } else {
        return Func(Index);
    }
}

} // namespace pictor::infra::task
