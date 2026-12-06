#pragma once
// ============================================================================
// Task.hpp — C++20 协程任务
// ============================================================================
//
// 协程三原则:
//   1. 惰性启动 + 内联执行: co_await 未启动任务时不挂起/入队, await_suspend
//      直接返回被等待句柄(对称转移), 在同一线程上开跑;
//   2. 对称转移: final_suspend 经 Continuation 槽交换直接把控制转移给等待者,
//      不递归、不爆栈;
//   3. 单消费者: 每个 Task 只能被 co_await 一次(移动语义 + 断言约束);
//      完成竞态经 Continuation 槽的"完成哨兵"交换协议恰好一次解决.
//
// 分配: 协程帧经 AllocatorFacade(Transient 语义的线程缓存)分配, 零系统堆;
//       帧的释放时机是 Task 析构(h.destroy()), 而非 final_suspend.
//
// 错误: 异常构建下捕获的异常在 await_resume 重新抛出; 无异常构建下
//       unhandled_exception 直接终止(基础设施错误), 业务错误请使用
//       Task<std::expected<T, TaskError>> 值通道.

#include <atomic>
#include <cassert>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/Job.hpp>

namespace pictor::infra::task {

template <typename T> class Task;

namespace detail {

/**
 * @brief 完成哨兵句柄: Continuation 槽的"任务已完成"标记.
 */
[[nodiscard]] inline std::coroutine_handle<> getDoneSentinelHandle() noexcept {
    return std::coroutine_handle<>::from_address(reinterpret_cast<void*>(static_cast<uintptr_t>(1)));
}

/**
 * @brief 任务值存储(非 void 特化).
 */
template <typename T>
struct TaskValueStorage {
    std::optional<T> Value;

    void setValue(T&& Item) { Value.emplace(std::move(Item)); }
    T takeValue() {
        T Item = std::move(*Value);
        Value.reset();
        return Item;
    }
};

/**
 * @brief 协程 promise 公共基: 续体槽 / 异常槽 / 启动标记 / 帧分配.
 * @note 帧内存经 AllocatorFacade 默认生命周期分配与释放(创建线程分配,
 *       执行/析构线程释放): 分配器的跨线程释放是安全的 —— ThreadCache 的
 *       空闲块回流由 CentralPool::returnBatch 按 span 分组归还到属主分片.
 */
struct TaskPromiseBase {
    std::atomic<std::coroutine_handle<>> Continuation{nullptr};
    std::exception_ptr Exception;
    std::atomic<bool> Started{false};   // 惰性启动标记(首次 co_await 时置位)
    std::atomic<bool> IsDetached{false}; // 分离任务: 终点自毁协程帧
    // 显式完成标志(release 存 / acquire 载): 跨线程观测完成不走 handle::done()
    // 的非规范保证, await_ready/isReady 一律经本标志读取.
    std::atomic<bool> Done{false};

    static void* operator new(size_t const Size) {
        return AllocatorFacade::allocate(Size, alignof(std::max_align_t), TaskResourceId, false, false);
    }
    static void* operator new(size_t const Size, std::align_val_t const Alignment) {
        return AllocatorFacade::allocate(Size, static_cast<size_t>(Alignment), TaskResourceId, false, false);
    }
    static void operator delete(void* Ptr, size_t const Size) noexcept {
        AllocatorFacade::deallocate(Ptr, Size, alignof(std::max_align_t), TaskResourceId);
    }
    static void operator delete(void* Ptr, size_t const Size, std::align_val_t const Alignment) noexcept {
        AllocatorFacade::deallocate(Ptr, Size, static_cast<size_t>(Alignment), TaskResourceId);
    }

    void unhandled_exception() noexcept {
#if HAS_EXCEPTIONS
        Exception = std::current_exception();
#else
        std::terminate();
#endif
    }

    /**
     * @brief 终点等待器: 对称转移续体; 无续体时挂起于终点, 由 Task 析构销毁.
     * @note 发布顺序契约(跨线程销毁安全的关键): 续体槽交换是帧的最后一处
     *       共享状态写入, Done 必须在交换之后发布 —— 跨线程轮询者(如持有
     *       Task 的线程经 isReady 观测完成)一旦看到 Done, 帧内已无任何
     *       未完成的共享写入, 其销毁帧与终点挂起的剩余步骤不再竞争.
     *       若先发布 Done 再交换, 轮询线程可在交换仍会写帧的窗口内销毁帧,
     *       造成写后释放(帧被复用即静默破坏新对象, 表现为偶发访问违例).
     * @note 分离任务(IsDetached 且无续体)在终点自毁协程帧 —— fire-and-forget
     *       的经典模式: 任务经其它 job 的对称转移完成时, 原始调度者早已返回,
     *       若不自毁则帧永久泄漏(并拖住其持有的全部资源). 分离帧无人观测
     *       Done, 自毁路径不再发布.
     */
    template <typename PromiseType>
    struct FinalAwaiter {
        bool await_ready() const noexcept { return false; }
        std::coroutine_handle<> await_suspend(std::coroutine_handle<PromiseType> Handle) noexcept {
            TaskPromiseBase& Promise = Handle.promise();
            // 先交换续体槽(帧的最后一处共享状态写入)……
            std::coroutine_handle<> const Continuation =
                Promise.Continuation.exchange(getDoneSentinelHandle(), std::memory_order_acq_rel);
            if (Continuation != nullptr && Continuation != getDoneSentinelHandle()) {
                // ……再发布完成标志(等待者经对称转移被唤醒, 不在 resume 中读 Done).
                Promise.Done.store(true, std::memory_order_release);
                return Continuation;
            }
            if (Promise.IsDetached.load(std::memory_order_relaxed)) {
                Handle.destroy();
            } else {
                // 无续体: 帧随后挂起于终点; Done 最后发布, 关闭跨线程销毁窗口.
                Promise.Done.store(true, std::memory_order_release);
            }
            return std::noop_coroutine();
        }
        void await_resume() const noexcept {}
    };
};

/**
 * @brief Task<T> 的 promise(T = void 见特化).
 */
template <typename T>
struct TaskPromise final : TaskPromiseBase {
    TaskValueStorage<T> Value;

    Task<T> get_return_object() noexcept;
    std::suspend_always initial_suspend() noexcept { return {}; }
    TaskPromiseBase::FinalAwaiter<TaskPromise> final_suspend() noexcept { return {}; }
    void return_value(T Item) { Value.setValue(std::move(Item)); }
};

template <>
struct TaskPromise<void> final : TaskPromiseBase {
    Task<void> get_return_object() noexcept;
    std::suspend_always initial_suspend() noexcept { return {}; }
    TaskPromiseBase::FinalAwaiter<TaskPromise> final_suspend() noexcept { return {}; }
    // 注意: co_return;(无值)要求 return_void 契约, 而非 return_value.
    void return_void() noexcept {}
};

/**
 * @brief co_await 一个 Task 的等待器(非 void 特化).
 */
template <typename T>
struct TaskAwaiter {
    std::coroutine_handle<TaskPromise<T>> Handle;

    explicit TaskAwaiter(std::coroutine_handle<TaskPromise<T>> InHandle) noexcept : Handle(InHandle) {}

    bool await_ready() const noexcept {
        return Handle.promise().Done.load(std::memory_order_acquire);
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> Caller) noexcept {
        TaskPromiseBase& Promise = Handle.promise();
        if (!Promise.Started.exchange(true, std::memory_order_acq_rel)) {
            // 内联启动: 尚未启动 → 设置续体并直接恢复被等待协程(同一线程)
            Promise.Continuation.store(Caller, std::memory_order_relaxed);
            return Handle;
        }
        std::coroutine_handle<> const Previous =
            Promise.Continuation.exchange(Caller, std::memory_order_acq_rel);
        if (Previous == getDoneSentinelHandle()) {
            return Caller;   // 完成竞态: 任务已完成, 自我恢复
        }
        if (Previous != nullptr) {
            // 契约违反: 第二个消费者(release 下同样 fatal, 绝不静默覆盖
            // 首个续体使其永久挂起); noexcept 边界把异常转为 terminate.
            throwLogicErrorException("Task 被多个消费者 co_await(单消费者契约)");
        }
        return std::noop_coroutine();
    }

    T await_resume() {
        TaskPromiseBase& Promise = Handle.promise();
#if HAS_EXCEPTIONS
        if (Promise.Exception) {
            std::rethrow_exception(Promise.Exception);
        }
#endif
        return static_cast<TaskPromise<T>&>(Promise).Value.takeValue();
    }
};

/**
 * @brief co_await 一个 Task 的等待器(void 特化).
 */
template <>
struct TaskAwaiter<void> {
    std::coroutine_handle<TaskPromise<void>> Handle;

    explicit TaskAwaiter(std::coroutine_handle<TaskPromise<void>> InHandle) noexcept : Handle(InHandle) {}

    bool await_ready() const noexcept {
        return Handle.promise().Done.load(std::memory_order_acquire);
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> Caller) noexcept {
        TaskPromiseBase& Promise = Handle.promise();
        if (!Promise.Started.exchange(true, std::memory_order_acq_rel)) {
            Promise.Continuation.store(Caller, std::memory_order_relaxed);
            return Handle;
        }
        std::coroutine_handle<> const Previous =
            Promise.Continuation.exchange(Caller, std::memory_order_acq_rel);
        if (Previous == getDoneSentinelHandle()) {
            return Caller;
        }
        if (Previous != nullptr) {
            throwLogicErrorException("Task 被多个消费者 co_await(单消费者契约)");
        }
        return std::noop_coroutine();
    }

    void await_resume() {
        TaskPromiseBase& Promise = Handle.promise();
#if HAS_EXCEPTIONS
        if (Promise.Exception) {
            std::rethrow_exception(Promise.Exception);
        }
#endif
    }
};

} // namespace detail

/**
 * @brief 惰性启动、单消费者、可移动的协程任务.
 * @tparam T 返回值类型(Task<void> 无返回值).
 * @note 只能移动后 co_await(co_await std::move(Task)); 析构仅允许于
 *       "已完成"或"从未启动"状态(挂起中销毁会悬空其续体, debug 断言).
 */
template <typename T>
class Task {
public:
    using promise_type = detail::TaskPromise<T>;

    Task() noexcept = default;
    explicit Task(std::coroutine_handle<promise_type> Handle) noexcept : Handle_(Handle) {}

    Task(Task&& Other) noexcept : Handle_(std::exchange(Other.Handle_, nullptr)) {}
    Task& operator=(Task&& Other) noexcept {
        if (this != &Other) {
            if (Handle_) {
                Handle_.destroy();
            }
            Handle_ = std::exchange(Other.Handle_, nullptr);
        }
        return *this;
    }
    Task(Task const&) = delete;
    Task& operator=(Task const&) = delete;

    ~Task() {
        if (Handle_) {
            assert((Handle_.promise().Done.load(std::memory_order_relaxed) ||
                    !Handle_.promise().Started.load(std::memory_order_relaxed)) &&
                   "Task 只能在完成后(或从未启动时)销毁: 挂起中销毁会悬空其续体");
            Handle_.destroy();
        }
    }

    /**
     * @brief 谓词: 是否持有协程.
     */
    explicit operator bool() const noexcept { return Handle_ != nullptr; }

    /**
     * @brief 谓词: 是否已完成(可无阻塞读取结果).
     */
    [[nodiscard]] bool isReady() const noexcept {
        return Handle_ != nullptr && Handle_.promise().Done.load(std::memory_order_acquire);
    }

    /**
     * @brief 获取类型擦除的协程句柄(供调度器桥接, 如 Job::fromCoroutine).
     */
    [[nodiscard]] std::coroutine_handle<> getHandle() const noexcept {
        return Handle_ ? std::coroutine_handle<>(Handle_) : std::coroutine_handle<>();
    }

    /**
     * @brief 标记为分离任务: 终点自毁协程帧(须在任务被调度前调用).
     * @note 与 detach() 配合: 标记 → 提交 → 放弃所有权.
     */
    Task& markDetached() & noexcept {
        if (Handle_) {
            Handle_.promise().IsDetached.store(true, std::memory_order_release);
        }
        return *this;
    }

    /**
     * @brief 放弃所有权: 句柄移交调度器, 本对象不再销毁协程帧.
     * @note 须先 markDetached() 并配合 Job::fromDetachedCoroutine(任务自毁);
     *       未提交即 detach 会泄漏帧.
     */
    void detach() && noexcept { Handle_ = nullptr; }

    /**
     * @brief 单消费者等待: 移动后 co_await, 内联启动未启动任务.
     */
    detail::TaskAwaiter<T> operator co_await() && noexcept { return detail::TaskAwaiter<T>(Handle_); }
    detail::TaskAwaiter<T> operator co_await() & = delete;

private:
    std::coroutine_handle<promise_type> Handle_ = nullptr;
};

namespace detail {

template <typename T>
inline Task<T> TaskPromise<T>::get_return_object() noexcept {
    return Task<T>(std::coroutine_handle<TaskPromise>::from_promise(*this));
}

inline Task<void> TaskPromise<void>::get_return_object() noexcept {
    return Task<void>(std::coroutine_handle<TaskPromise>::from_promise(*this));
}

} // namespace detail

} // namespace pictor::infra::task
