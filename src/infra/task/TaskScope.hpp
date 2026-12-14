#pragma once
// ============================================================================
// TaskScope.hpp — 结构化并发作用域与 ParallelFor(公开接口)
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
//
// 内部实现(作用域状态 / join 等待器 / 迭代分派 / spawn 概念)位于
// impl/TaskScopeImpl.hpp, 命名空间 infra::task, 不对外暴露.

#include <algorithm>
#include <atomic>
#include <cassert>
#include <coroutine>
#include <cstddef>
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
#include <infra/task/impl/TaskScopeImpl.hpp>

namespace infra {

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
     * @return bool  await_suspend 的 bool 语义(C++23 [expr.await]/5.3):
     *        true  = 保持挂起(提交成功: 恢复作业稍后在池上唤醒本协程);
     *        false = 不挂起立即继续(提交失败/池停止: 内联推进, await_resume
     *        检测停止状态返回 Cancelled —— 避免池停止后协程永久悬挂).
     * @note 语义切勿倒置: 提交成功却返回 false 会让协程不挂起继续执行, 而已
     *       入队的恢复任务稍后仍会恢复这个(可能已完成的)协程 —— 恢复已
     *       完成/已析构帧属未定义行为, 表现为跳入已释放内存的偶发崩溃.
     */
    bool await_suspend(std::coroutine_handle<> Handle) const noexcept {
        return Pool_->submit(Job::fromCoroutine(Handle));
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

/**
 * @brief 结构化并发作用域.
 * @note 不可拷贝; 析构前必须 join(否则 debug 断言).
 */
class TaskScope {
public:
    /**
     * @brief 构造作用域(内部创建 stop_source).
     */
    explicit TaskScope(WorkerPool& Pool = WorkerPool::global())
        : Pool_(Pool)
        , State_(std::make_shared<task::TaskScopeState>()) {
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
     * @tparam F 返回 Task<std::expected<void, TaskError>>.
     * @note 任一子任务失败 → 记录首错并请求取消全部兄弟.
     * @note 帧分配失败(AllocatorFacade IsNoThrow=false)等创建期异常: 结算
     *       Pending 计数(避免 join 永久挂起)后原样重抛给调用方.
     */
    template <typename F>
        requires task::CSpawnableTaskProducer<F>
    void spawn(F&& Func) {
        State_->Pending.fetch_add(1, std::memory_order_relaxed);
#if HAS_EXCEPTIONS
        try {
#endif
            // Func 被转发进 makeSpawnWrapper 的【按值】参数: 临时 lambda 在调用
            // 表达式结束前同步搬入 wrapper 协程帧, 之后销毁临时对象无悬空.
            Task<void> Wrapper = makeSpawnWrapper(std::forward<F>(Func), State_);
            Wrapper.markDetached();   // 必须在调度前标记: 终点自毁由任务自身完成
            if (!Pool_.submit(Job::fromDetachedCoroutine(Wrapper.getHandle()))) {
                // 池拒绝(停止中): 模拟失败, 避免 join 永久挂起
                task::doChildFinished(State_, std::unexpected(makeScopeFailedError("pool rejected spawned task")));
            } else {
                std::move(Wrapper).detach();
            }
#if HAS_EXCEPTIONS
        } catch (...) {
            // 协程帧分配等创建期异常: 结算 Pending 后重抛 —— join 不会因本
            // spawn 永久挂起(正常/异常/创建失败三条路径恰好结算一次).
            task::doChildFinished(State_, std::unexpected(makeScopeFailedError("spawn: task frame allocation failed")));
            throw;
        }
#endif
    }

    /**
     * @brief 等待全部子任务完成, 返回首错或 Ok.
     * @note 与 join 并发的 spawn 按"认领点"线性化: 认领前落位的 spawn 其完成
     *       事件必被本轮 join 消费; 认领后落位的视为 join 返回后的新工作
     *       (完成事件留给下一次 join). 不存在同一协程被恢复两次的路径
     *       (见 impl/TaskScopeImpl.hpp 的 ScopeJoinAwaiter 状态机).
     */
    [[nodiscard]] Task<std::expected<void, TaskError>> join() {
        task::TaskScopeState& State = *State_;
        // P1 修复: 完成事件可能跨批次早到(计数归零、哨兵落位前又有新 spawn
        // 落位的窗口内被唤醒)—— 循环复核 Pending, 保证返回时确无未完成子任务.
        while (State.Pending.load(std::memory_order_acquire) != 0) {
            co_await task::ScopeJoinAwaiter{&State};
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
     * @param Func F  【按值】收可调用对象: 协程参数副本在 initial_suspend 之前
     *             同步落入协程帧([dcl.fct.def.coroutine]/13), 因此调用点的
     *             临时 lambda 在 spawn 返回后被销毁也无妨 —— 帧内存活到
     *             任务执行完毕. 若按引用收(F&&), 帧内只存指向临时对象的
     *             引用, 池线程恢复执行时即悬空 UAF.
     */
    template <typename F>
        requires task::CSpawnableTaskProducer<F>
    static Task<void> makeSpawnWrapper(F Func, std::shared_ptr<task::TaskScopeState> State) {
        // 工厂同步调用与 co_await 同处一个 try: Func() 若在 try 外同步抛出,
        // 异常走 unhandled_exception → 分离任务终点自毁 → doChildFinished
        // 永不执行 → Pending 泄漏、join 永久挂起. 移入 try 后所有退出路径
        // (工厂抛出 / co_await 抛出 / 正常)恰好结算一次计数.
        std::expected<void, TaskError> Result{};
#if HAS_EXCEPTIONS
        try {
            Task<std::expected<void, TaskError>> Child = Func();
            Result = co_await std::move(Child);
        } catch (std::exception const& Exception) {
            Result = std::unexpected(makeScopeFailedError(Exception.what()));
        } catch (...) {
            Result = std::unexpected(makeScopeFailedError("spawned task threw unknown exception"));
        }
#else
        Task<std::expected<void, TaskError>> Child = Func();
        Result = co_await std::move(Child);
#endif
        task::doChildFinished(State, std::move(Result));
        co_return;
    }

    WorkerPool& Pool_;
    std::shared_ptr<task::TaskScopeState> State_;
};

/**
 * @brief 并行 for(基于 TaskScope, 任一迭代失败即取消其余).
 * @tparam F 可调用对象(size_t), 返回 void 或 std::expected<void, TaskError>.
 */
template <typename F>
    requires std::invocable<F, size_t>
[[nodiscard]] Task<std::expected<void, TaskError>> doParallelFor(
    WorkerPool& Pool, size_t Count, F Func, size_t Grain = 0) {
    using ItemResult = std::invoke_result_t<F, size_t>;
    static_assert(std::is_void_v<ItemResult> || std::convertible_to<ItemResult, std::expected<void, TaskError>>,
                  "parallelFor: Func 必须返回 void 或 std::expected<void, TaskError>");

    if (Count == 0) {
        co_return {};
    }

    // Func 按值收参: 实参在【调用点】(协程帧构造前)即完成拷贝/移动, 帧内
    // 持有的是自有副本而非指向调用方临时的引用 —— 惰性启动(suspend_always)
    // 下"保存任务、下一条语句再 co_await"也安全. 共享持有可调用对象:
    // 子任务 lambda 按值捕获持有者, 与本协程帧的寿命解耦.
    auto const FuncHolder = std::make_shared<std::decay_t<F>>(std::move(Func));

    size_t const WorkerCount = std::max<size_t>(1, Pool.getWorkerCount());
    size_t const GrainSize   = Grain != 0 ? Grain : std::max<size_t>(1, Count / (WorkerCount * 4));
    // P1 修复: 除法形式避免 Count + GrainSize - 1 回绕.
    size_t const ChunkCount  = Count / GrainSize + (Count % GrainSize != 0 ? 1 : 0);

    if (ChunkCount == 1) {
        for (size_t Index = 0; Index < Count; ++Index) {
            std::expected<void, TaskError> Result = task::invokeParallelItem(*FuncHolder, Index);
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
                std::expected<void, TaskError> Result = task::invokeParallelItem(*FuncHolder, Index);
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
 * @note P1 修复: 直接转发到按值入口(doParallelFor 在调用点完成拷贝/移动),
 *       不再创建一层借用 F&& 的惰性协程 —— "保存任务、稍后再等待"时无悬空.
 */
template <typename F>
    requires std::invocable<F, size_t>
[[nodiscard]] Task<std::expected<void, TaskError>> parallelFor(size_t Count, F&& Func, size_t Grain = 0) {
    return doParallelFor(WorkerPool::global(), Count, std::forward<F>(Func), Grain);
}

} // namespace infra
