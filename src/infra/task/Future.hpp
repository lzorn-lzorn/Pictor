#pragma once
// ============================================================================
// Future.hpp — 单生产者·多消费者数据端口(协程依赖图的基本元件)
// ============================================================================
//
// 完成协议: trySetXxx 以 CAS 0→终态 恰好一次成功; 成功后 drain() 弹空续体栈,
// 全部等待者按各自 Priority/Affinity 经调度器 Sink 重新入队(无 Sink/被拒时
// 内联恢复兜底). "压栈后复核状态 + Claimed 认领"消除完成竞态(晚压栈者自我
// 恢复, 早压栈者由 drain 恢复, 二者互斥, 无双恢复).
//
// T 需可拷贝(多消费者各自拷贝); 单消费者移动语义请使用 infra::Task<T>.

#include <atomic>
#include <coroutine>
#include <expected>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/Job.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace infra {

template <typename T> class Future;
template <typename T> class Promise;
template <typename T> struct NodePort;   // 定义见 FlowGraph.hpp(图内协程端口视图)
struct NodeContext;                      // 定义见 FlowGraph.hpp
class FlowBuilder;                       // 定义见 FlowGraph.hpp

namespace task {

/**
 * @brief 任务模块保留的 Future 分配资源域.
 */
inline constexpr uint32_t FlowResourceId = 0xFFFFF200u;

/**
 * @brief 完成扇出目的地(由 TaskSystem / FlowGraph 发布).
 */
struct SchedulerSink {
    bool (*Submit)(void* Owner, Job Item, EPriority Priority) noexcept          = nullptr;
    bool (*SubmitNamed)(void* Owner, Job Item, ENamedThread Thread) noexcept    = nullptr;
    void* Owner = nullptr;
};

/**
 * @brief 进程级调度器 Sink(Promise 创建时捕获; TaskSystem::initialize 发布).
 */
inline std::atomic<SchedulerSink*> GTaskSystemSink{nullptr};

/**
 * @brief 命名线程挂起/恢复观测钩子(TaskSystem::initialize 发布; 近似计数).
 */
inline std::atomic<void (*)(ENamedThread)> GNamedThreadSuspendHook{nullptr};
inline std::atomic<void (*)(ENamedThread)> GNamedThreadResumeHook{nullptr};

enum class EFutureStatus : uint32_t { Pending = 0, Value = 1, Error = 2, Cancelled = 3 };

/**
 * @brief 端口上的一个等待者记录(经引擎分配器分配, 恢复后归还).
 * @note 无认领标志: 恢复的恰好一次由"栈摘链/排空"原子协议仲裁(见
 *       FutureAwaiter::await_suspend 与 FutureStateBase::drain).
 */
struct FutureContinuation {
    FutureContinuation*  Next{nullptr};
    std::coroutine_handle<> Handle{};          // ResumeInvoke 为空时使用
    void* ResumeData = nullptr;                // 节点恢复载荷(经 thunk, 带回状态机)
    void (*ResumeInvoke)(void*) noexcept = nullptr;
    EPriority    Priority = EPriority::Normal;
    ENamedThread Affinity = ENamedThread::Any;
};

/**
 * @brief 端口共享状态基类(类型擦除; 图内核/扇出协议在此, 值与类型在派生).
 */
struct FutureStateBase {
    std::atomic<uint32_t> Status{0};
    TaskError Error;
    std::atomic<FutureContinuation*> Continuations{nullptr};
    SchedulerSink Sink;

    virtual ~FutureStateBase() = default;

    [[nodiscard]] bool trySetError(TaskError Error);
    [[nodiscard]] bool trySetCancelled();
    /** @brief 复用前复位(仅外部输入端口在每轮图执行前调用). */
    virtual void resetForReuse() noexcept;
    void drain() noexcept;
};

/**
 * @brief 类型化端口状态(T 可拷贝).
 */
template <typename T>
struct FutureState final : FutureStateBase {
    std::optional<T> Value;

    [[nodiscard]] bool trySetValue(T Item) {
        // P0-1 修复: 载荷先于终态发布 —— 消费者经 acquire 读到终态时值必已构造;
        // 值构造抛出时发布 Error 终态并扇出(等待者不悬挂), 异常交还调用方.
#if HAS_EXCEPTIONS
        try {
            Value.emplace(std::move(Item));
        } catch (...) {
            (void)trySetError(makeScopeFailedError("future value construction threw"));
            throw;
        }
#else
        Value.emplace(std::move(Item));
#endif
        uint32_t Expected = 0;
        if (!Status.compare_exchange_strong(Expected, 1, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
            return false;
        }
        drain();
        return true;
    }
    void resetForReuse() noexcept override {
        Status.store(0, std::memory_order_relaxed);
        Continuations.store(nullptr, std::memory_order_relaxed);
        Error = {};
        Value.reset();
    }
};

template <>
struct FutureState<void> final : FutureStateBase {
    [[nodiscard]] bool trySetDone() {
        uint32_t Expected = 0;
        if (!Status.compare_exchange_strong(Expected, 1, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
            return false;
        }
        drain();
        return true;
    }
    void resetForReuse() noexcept override {
        Status.store(0, std::memory_order_relaxed);
        Continuations.store(nullptr, std::memory_order_relaxed);
        Error = {};
    }
};

/**
 * @brief 创建类型化端口状态(图构建器的端口工厂; 亦供 Promise 复用).
 */
template <typename T>
[[nodiscard]] inline std::shared_ptr<FutureState<T>> makeFutureState() {
    return std::make_shared<FutureState<T>>();
}

/**
 * @brief 类型擦除端口工厂(返回基类指针, 供函数指针数组存储).
 */
template <typename T>
[[nodiscard]] inline std::shared_ptr<FutureStateBase> makeFutureStateErased() {
    return makeFutureState<T>();
}

/**
 * @brief 恢复续体的统一 thunk(入队/内联共用; 结束后归还记录).
 */
inline Job makeContinuationJob(FutureContinuation* C) noexcept {
    return Job{C, [](void* Raw) noexcept {
        FutureContinuation* const Self = static_cast<FutureContinuation*>(Raw);
        if (Self->Affinity != ENamedThread::Any) {
            if (auto const Hook = GNamedThreadResumeHook.load(std::memory_order_relaxed)) {
                Hook(Self->Affinity);
            }
        }
        if (Self->ResumeInvoke != nullptr) {
            Self->ResumeInvoke(Self->ResumeData);
        } else {
            Self->Handle.resume();
        }
        AllocatorFacade::deallocate(Self, sizeof(FutureContinuation), alignof(FutureContinuation), FlowResourceId);
    }};
}

/**
 * @brief co_await 一个端口的等待器(多消费者).
 * @note ResumeInvoke 非空时恢复经节点 thunk(图内节点状态机); 为空时直接
 *       resume 协程句柄(普通协程消费者).
 */
template <typename T>
struct FutureAwaiter {
    std::shared_ptr<FutureState<T>> State;
    EPriority    Priority = EPriority::Normal;
    ENamedThread Affinity = ENamedThread::Any;
    void* ResumeData = nullptr;
    void (*ResumeInvoke)(void*) noexcept = nullptr;

    [[nodiscard]] bool await_ready() const noexcept {
        return State->Status.load(std::memory_order_acquire) != 0;
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> Caller) noexcept {
        if (Affinity != ENamedThread::Any) {
            if (auto const Hook = GNamedThreadSuspendHook.load(std::memory_order_relaxed)) {
                Hook(Affinity);
            }
        }
        auto* const C = new (AllocatorFacade::allocate(
            sizeof(FutureContinuation), alignof(FutureContinuation), FlowResourceId, false, false))
            FutureContinuation{};
        C->Handle       = Caller;
        C->Priority     = Priority;
        C->Affinity     = Affinity;
        C->ResumeData   = ResumeData;
        C->ResumeInvoke = ResumeInvoke;

        FutureContinuation* Head = State->Continuations.load(std::memory_order_relaxed);
        do { C->Next = Head; }
        while (!State->Continuations.compare_exchange_weak(
            Head, C, std::memory_order_acq_rel, std::memory_order_relaxed));

        // P0-2 修复: 完成竞态经"摘链"原子仲裁, 恢复恰好一次且节点无悬空访问:
        //   * 仍 Pending: 挂起, 由完成方 drain 弹栈投递;
        //   * 已终态: 尝试把 C 从栈头摘回 —— 摘回成功 = 压栈晚于 drain 弹栈,
        //     本线程独占 C(自恢复, 对称转移), 并代为排空其余竞态压入者;
        //     摘回失败 = C 已被 drain 取走或位于其后压入者之下, 由对应的
        //     drain 投递 —— 两条路径互斥, 无双恢复、无已释放节点访问.
        if (State->Status.load(std::memory_order_acquire) != 0) {
            FutureContinuation* Expected = C;
            if (State->Continuations.compare_exchange_strong(
                    Expected, C->Next, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                State->drain();   // 排空剩余竞态压入者(C 已摘回, 不在其中)
                AllocatorFacade::deallocate(C, sizeof(FutureContinuation), alignof(FutureContinuation), FlowResourceId);
                if (Affinity != ENamedThread::Any) {
                    if (auto const Hook = GNamedThreadResumeHook.load(std::memory_order_relaxed)) {
                        Hook(Affinity);
                    }
                }
                return Caller;
            }
        }
        return std::noop_coroutine();
    }

    [[nodiscard]] std::expected<T, TaskError> await_resume() const {
        switch (State->Status.load(std::memory_order_acquire)) {
            case 1:
                if constexpr (std::is_void_v<T>) {
                    return {};
                } else {
                    return *State->Value;   // 多消费者: 各自拷贝
                }
            case 2:  return std::unexpected(State->Error);
            default: return std::unexpected(makeCancelledError("future cancelled"));
        }
    }
};

} // namespace task

template <typename T>
class Future {
public:
    Future() = default;

    [[nodiscard]] bool isValid() const noexcept { return State != nullptr; }
    [[nodiscard]] bool isReady() const noexcept {
        return State != nullptr && State->Status.load(std::memory_order_acquire) != 0;
    }

    /** @brief 多消费者 await(可拷贝, 可被任意多个协程 co_await). */
    [[nodiscard]] task::FutureAwaiter<T> operator co_await() const noexcept {
        return task::FutureAwaiter<T>{State, EPriority::Normal, ENamedThread::Any, nullptr, nullptr};
    }

private:
    friend class Promise<T>;
    friend class FlowBuilder;
    template <typename> friend struct NodePort;
    friend struct NodeContext;
    explicit Future(std::shared_ptr<task::FutureState<T>> InState) noexcept : State(std::move(InState)) {}
    std::shared_ptr<task::FutureState<T>> State;
};

template <typename T>
class Promise {
public:
    /** @brief 创建端口(捕获进程级 Sink 为完成扇出目的地). */
    Promise() : State(task::makeFutureState<T>()) {
        if (auto const Sink = task::GTaskSystemSink.load(std::memory_order_acquire)) {
            State->Sink = *Sink;
        }
    }

    [[nodiscard]] bool setValue(T Item)      { return State->trySetValue(std::move(Item)); }
    [[nodiscard]] bool setError(TaskError E) { return State->trySetError(std::move(E)); }
    [[nodiscard]] bool setCancelled()        { return State->trySetCancelled(); }
    [[nodiscard]] Future<T> getFuture() const noexcept { return Future<T>(State); }

    /**
     * @brief 从既有共享状态构造(图内核为节点装配输出端口时使用).
     */
    explicit Promise(std::shared_ptr<task::FutureState<T>> InState) noexcept : State(std::move(InState)) {}

private:
    std::shared_ptr<task::FutureState<T>> State;
};

template <>
class Promise<void> {
public:
    Promise() : State(task::makeFutureState<void>()) {
        if (auto const Sink = task::GTaskSystemSink.load(std::memory_order_acquire)) {
            State->Sink = *Sink;
        }
    }

    [[nodiscard]] bool setDone()            { return State->trySetDone(); }
    [[nodiscard]] bool setError(TaskError E) { return State->trySetError(std::move(E)); }
    [[nodiscard]] bool setCancelled()        { return State->trySetCancelled(); }
    [[nodiscard]] Future<void> getFuture() const noexcept { return Future<void>(State); }

    /**
     * @brief 从既有共享状态构造(图内核为节点装配信号端口时使用).
     */
    explicit Promise(std::shared_ptr<task::FutureState<void>> InState) noexcept : State(std::move(InState)) {}

private:
    std::shared_ptr<task::FutureState<void>> State;
};

} // namespace infra
