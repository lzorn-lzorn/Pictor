#pragma once
// ============================================================================
// TaskScope.hpp — 结构化并发作用域与 ParallelFor
// ============================================================================
//
// TaskScope:
//   * spawn 立即把子任务调度到线程池(非惰性), 子任务失败记录首错并
//     请求作用域取消(stop_source);
//   * join 挂起至全部子任务完成, 返回首错或 Ok;
//   * 子任务经 CancellationPoint(co_await scope.getCancellationPoint())或
//     isStopRequested() 协作式响应取消(热循环用后者, 免让出);
//   * 析构前必须 join(debug 断言); State 由子任务 shared_ptr 持有,
//     迟到的子任务完成不会访问已析构的作用域.
//
// ParallelFor:
//   默认粒度 n / (workers × 4), 基于 TaskScope; 任一迭代失败即取消其余.

#include <atomic>
#include <coroutine>
#include <expected>
#include <memory>
#include <mutex>
#include <stop_token>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/task/Job.hpp>
#include <infra/task/Task.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace pictor::infra::task {

/**
 * @brief Task 值类型萃取(供概念约束).
 */
template <typename T> struct TaskTraits;
template <typename T> struct TaskTraits<Task<T>> {
    using Value = T;
};

/**
 * @brief 概念: 可 spawn 的任务生产者(返回 Task<std::expected<void, TaskError>>).
 */
template <typename F>
concept CSpawnableTaskProducer =
    std::invocable<F> &&
    requires { typename TaskTraits<std::invoke_result_t<F>>::Value; } &&
    std::same_as<typename TaskTraits<std::invoke_result_t<F>>::Value, std::expected<void, TaskError>>;

/**
 * @brief 协作式取消检查点: 挂起让出当前 worker, 恢复后检查取消状态.
 * @note 热循环请改用 TaskScope::isStopRequested()(零让出)自行检查.
 */
class CancellationPoint {
public:
    CancellationPoint(WorkerPool& Pool, std::stop_token Token) noexcept
        : Pool_(&Pool), Token_(std::move(Token)) {
    }

    bool await_ready() const noexcept {
        return Token_.stop_requested() || Pool_->isStopping();
    }

    /**
     * @brief 把恢复任务提交回池并挂起.
     * @return bool  await_suspend 的 bool 语义: false = 挂起(提交成功后让出,
     *         控制权归还恢复者), true = 不挂起(提交失败/池停止时继续内联
     *         执行, 由 await_resume 检测停止状态并返回 Cancelled —— 避免
     *         池停止后协程永久悬挂).
     * @note 语义切勿倒置: 提交成功却返回 true 会让协程不挂起继续执行, 而已
     *       入队的恢复任务稍后仍会恢复这个(可能已完成的)协程 —— 恢复已
     *       完成/已析构帧属未定义行为, 表现为跳入已释放内存的偶发崩溃.
     */
    bool await_suspend(std::coroutine_handle<> Handle) const noexcept {
        return !Pool_->submit(Job::fromCoroutine(Handle));
    }

    [[nodiscard]] std::expected<void, TaskError> await_resume() const {
        if (Token_.stop_requested() || Pool_->isStopping()) {
            return std::unexpected(makeCancelledError("task scope cancelled"));
        }
        return {};
    }

private:
    WorkerPool* Pool_ = nullptr;
    std::stop_token Token_;
};

namespace detail {

/**
 * @brief 作用域共享状态(子任务持有 shared_ptr, 晚完成安全).
 */
struct TaskScopeState {
    std::atomic<int32_t> Pending{0};
    std::atomic<bool> Failed{false};
    std::atomic<std::coroutine_handle<>> JoinContinuation{nullptr};
    std::stop_source Stop;
    TaskError FirstError;
    std::mutex ErrorMutex;
};

/**
 * @brief join 等待器: 挂起至全部子任务完成.
 * @note 完成事件可能"早到"(spawn 循环尚未结束前 Pending 瞬时归零, 事件先行
 *       落位为完成哨兵), 因此哨兵路径必须复核 Pending 是否确已归零:
 *       未归零则保持注册(本次 exchange 已把续体重写回槽位), 等待下一次
 *       归零事件; 确已归零才自恢复. 这避免 join 在 spawn 仍在进行时被
 *       错误唤醒.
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
            // 契约违反: 同一作用域被并发 join(单消费者). 无异常构建同样终止
            // (noexcept 边界把异常转为 terminate), 绝不允许静默覆盖首个续体.
            throwLogicErrorException("TaskScope::join 被并发调用(单消费者契约)");
        }
        return std::noop_coroutine();
    }

    void await_resume() const noexcept {}
};

/**
 * @brief 记录首错并请求作用域取消.
 */
inline void doRecordScopeFailure(std::shared_ptr<TaskScopeState> const& State, TaskError Error) {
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
                            std::expected<void, TaskError> Result) {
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

} // namespace detail

/**
 * @brief 结构化并发作用域.
 * @note 不可拷贝; 析构前必须 join(否则 debug 断言).
 */
class TaskScope {
public:
    /**
     * @brief 构造作用域(内部创建 stop_source).
     * @param Pool WorkerPool&  子任务调度池.
     */
    explicit TaskScope(WorkerPool& Pool = WorkerPool::global())
        : Pool_(Pool)
        , State_(std::make_shared<detail::TaskScopeState>()) {
    }

    TaskScope(TaskScope const&) = delete;
    TaskScope& operator=(TaskScope const&) = delete;

    ~TaskScope() {
        assert(State_->Pending.load(std::memory_order_acquire) == 0 &&
               "TaskScope 必须在 join 完成后销毁");
    }

    /**
     * @brief 作用域取消令牌.
     */
    [[nodiscard]] std::stop_token getStopToken() const noexcept { return State_->Stop.get_token(); }

    /**
     * @brief 谓词: 作用域是否已请求取消(热循环内检查用, 零让出).
     */
    [[nodiscard]] bool isStopRequested() const noexcept { return State_->Stop.stop_requested(); }

    /**
     * @brief 构造协作式取消检查点(co_await 它).
     */
    [[nodiscard]] CancellationPoint getCancellationPoint() const noexcept {
        return CancellationPoint(Pool_, getStopToken());
    }

    /**
     * @brief 立即调度一个子任务(非惰性; 加入 Pending 计数).
     * @tparam F CSpawnableTaskProducer  返回 Task<std::expected<void, TaskError>>.
     * @param Func F&&  任务体.
     * @note 任一子任务失败 → 记录首错并请求取消全部兄弟.
     */
    template <typename F>
        requires CSpawnableTaskProducer<F>
    void spawn(F&& Func) {
        State_->Pending.fetch_add(1, std::memory_order_relaxed);
        // Func 被转发进 makeSpawnWrapper 的【按值】参数: 临时 lambda 在调用
        // 表达式结束前同步搬入 wrapper 协程帧, 之后销毁临时对象无悬空.
        Task<void> Wrapper = makeSpawnWrapper(std::forward<F>(Func), State_);
        Wrapper.markDetached();   // 必须在调度前标记: 终点自毁由任务自身完成
        if (!Pool_.submit(Job::fromDetachedCoroutine(Wrapper.getHandle()))) {
            // 池拒绝(停止中): 模拟失败, 避免 join 永久挂起
            detail::doChildFinished(State_, std::unexpected(makeScopeFailedError("pool rejected spawned task")));
        } else {
            std::move(Wrapper).detach();
        }
    }

    /**
     * @brief 等待全部子任务完成, 返回首错或 Ok.
     */
    [[nodiscard]] Task<std::expected<void, TaskError>> join() {
        detail::TaskScopeState& State = *State_;
        if (State.Pending.load(std::memory_order_acquire) != 0) {
            co_await detail::ScopeJoinAwaiter{&State};
        }
        if (State.Failed.load(std::memory_order_acquire)) {
            std::lock_guard Lock(State.ErrorMutex);
            co_return std::unexpected(State.FirstError);
        }
        co_return {};
    }

private:
    /**
     * @brief 子任务包装: 执行 + 失败记录 + 末位完成唤醒 join.
     * @tparam F CSpawnableTaskProducer  返回 Task<std::expected<void, TaskError>>.
     * @param Func F  【按值】收可调用对象: 协程参数副本在 initial_suspend 之前
     *             同步落入协程帧([dcl.fct.def.coroutine]/13), 因此调用点的
     *             临时 lambda 在 spawn 返回后被销毁也无妨 —— 帧内存活到
     *             任务执行完毕. 若按引用收(F&&), 帧内只存指向临时对象的
     *             引用, 池线程恢复执行时即悬空 UAF.
     */
    template <typename F>
        requires CSpawnableTaskProducer<F>
    static Task<void> makeSpawnWrapper(F Func, std::shared_ptr<detail::TaskScopeState> State) {
        Task<std::expected<void, TaskError>> Child = Func();
        std::expected<void, TaskError> Result{};
#if HAS_EXCEPTIONS
        try {
            Result = co_await std::move(Child);
        } catch (std::exception const& Exception) {
            Result = std::unexpected(makeScopeFailedError(Exception.what()));
        } catch (...) {
            Result = std::unexpected(makeScopeFailedError("spawned task threw unknown exception"));
        }
#else
        Result = co_await std::move(Child);
#endif
        detail::doChildFinished(State, std::move(Result));
        co_return;
    }

    WorkerPool& Pool_;
    std::shared_ptr<detail::TaskScopeState> State_;
};

namespace detail {

/**
 * @brief ParallelFor 单次迭代调用(按返回类型分派: void / expected).
 */
template <typename F>
[[nodiscard]] std::expected<void, TaskError> invokeParallelItem(F& Func, size_t const Index) {
    if constexpr (std::is_void_v<std::invoke_result_t<F, size_t>>) {
        Func(Index);
        return {};
    } else {
        return Func(Index);
    }
}

} // namespace detail

/**
 * @brief 并行 for(基于 TaskScope, 任一迭代失败即取消其余).
 * @tparam F 可调用对象(size_t), 返回 void 或 std::expected<void, TaskError>.
 * @param Pool WorkerPool&  执行池.
 * @param Count size_t  迭代次数.
 * @param Func F&&  迭代体.
 * @param Grain size_t  分块粒度(0 = 自动: n / (workers × 4)).
 * @return Task<std::expected<void, TaskError>>  首错或 Ok.
 */
template <typename F>
    requires std::invocable<F, size_t>
[[nodiscard]] Task<std::expected<void, TaskError>> parallelFor(
    WorkerPool& Pool, size_t Count, F&& Func, size_t Grain = 0) {
    using ItemResult = std::invoke_result_t<F, size_t>;
    static_assert(std::is_void_v<ItemResult> || std::convertible_to<ItemResult, std::expected<void, TaskError>>,
                  "parallelFor: Func 必须返回 void 或 std::expected<void, TaskError>");

    if (Count == 0) {
        co_return {};
    }

    // 共享持有可调用对象: 子任务 lambda 按值捕获持有者, 与本协程帧的寿命解耦
    // (临时 lambda 经 forward 搬入持有者; 块内任务与单块路径统一经 *FuncHolder 调用).
    auto const FuncHolder = std::make_shared<std::decay_t<F>>(std::forward<F>(Func));

    size_t const WorkerCount = std::max<size_t>(1, Pool.getWorkerCount());
    size_t const GrainSize   = Grain != 0 ? Grain : std::max<size_t>(1, Count / (WorkerCount * 4));
    size_t const ChunkCount  = (Count + GrainSize - 1) / GrainSize;

    if (ChunkCount == 1) {
        for (size_t Index = 0; Index < Count; ++Index) {
            std::expected<void, TaskError> Result = detail::invokeParallelItem(*FuncHolder, Index);
            if (!Result) {
                co_return Result;
            }
        }
        co_return {};
    }

    TaskScope Scope(Pool);
    for (size_t Chunk = 0; Chunk < ChunkCount; ++Chunk) {
        size_t const Begin = Chunk * GrainSize;
        size_t const End   = std::min(Count, Begin + GrainSize);
        Scope.spawn([&Scope, FuncHolder, Begin, End]() -> Task<std::expected<void, TaskError>> {
            for (size_t Index = Begin; Index < End; ++Index) {
                if (Scope.isStopRequested()) {
                    co_return std::unexpected(makeCancelledError("parallelFor cancelled"));
                }
                std::expected<void, TaskError> Result = detail::invokeParallelItem(*FuncHolder, Index);
                if (!Result) {
                    co_return Result;
                }
            }
            co_return {};
        });
    }
    co_return co_await Scope.join();
}

/**
 * @brief 并行 for(默认全局线程池).
 */
template <typename F>
    requires std::invocable<F, size_t>
[[nodiscard]] Task<std::expected<void, TaskError>> parallelFor(size_t Count, F&& Func, size_t Grain = 0) {
    co_return co_await parallelFor(WorkerPool::global(), Count, std::forward<F>(Func), Grain);
}

} // namespace pictor::infra::task
