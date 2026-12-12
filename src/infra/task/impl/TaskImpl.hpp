#pragma once
// ============================================================================
// TaskImpl.hpp — Task 协程内部实现(promise / awaiter / 完成哨兵 / 契约 fatal)
// ============================================================================
//
// 内部实现(命名空间 infra::task): 由公开头 Task.hpp 引入. 用户仅通过
// infra::Task<T> 使用, 不直接触碰本头文件.

#include <atomic>
#include <coroutine>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/Job.hpp>

namespace infra {
    template <typename T> class Task;
}

namespace infra::task {

/**
 * @brief 完成哨兵句柄: Continuation 槽的"任务已完成"标记.
 */
[[nodiscard]] inline std::coroutine_handle<> getDoneSentinelHandle() noexcept {
    return std::coroutine_handle<>::from_address(reinterpret_cast<void*>(static_cast<uintptr_t>(1)));
}

/**
 * @brief 契约违反的 fatal 兜底: 先落盘消息再终止.
 * @note await_suspend 为 noexcept —— 直接抛 throwLogicErrorException 会立即
 *       std::terminate, 默认 terminate handler 不打印消息(无异常构建下
 *       throwFormatted 亦直接 terminate), 排障只剩一个无上下文的 terminate.
 *       这里先把消息写到 stderr, 再走抛/终止路径, 保证两种构建都可见诊断.
 */
[[noreturn]] inline void failContract(char const* Message) noexcept {
    std::fputs("[pictor:task] 契约违反: ", stderr);
    std::fputs(Message, stderr);
    std::fputc('\n', stderr);
    throwLogicErrorException(Message);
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
 * @note 帧分配(operator new, IsNoThrow=false)失败时异常在【任务创建点】
 *       抛出 —— 调用方(TaskScope::spawn)须结算自身计数后重抛, 见其
 *       创建期异常处理.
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
     * @note 发布顺序: 续体槽交换是【本库代码】对帧的最后一处共享状态写入,
     *       Done 在其后以 release 发布 —— 使经 isReady/await_ready 看到 Done
     *       的读者必然能看到结果值与续体槽交换结果(不会读到半成品).
     * @note 跨线程销毁契约: 协程运行库在 await_suspend 前后的帧内收尾写
     *       (恢复索引落位)属实现细节, Done 可见【不】等价于运行库已完全退出
     *       该帧. 因此 isReady()==true 仅保证结果已可读; 销毁 Task 必须发生在
     *       co_await 返回(await_resume)之后、或任务从未启动时 —— 不得以
     *       "轮询 isReady() 后立即在其它线程析构"作为销毁依据.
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
            // 先交换续体槽(本库代码对帧的最后一处共享状态写入)……
            std::coroutine_handle<> const NextHandle =
                Promise.Continuation.exchange(getDoneSentinelHandle(), std::memory_order_acq_rel);
            if (NextHandle != nullptr && NextHandle != getDoneSentinelHandle()) {
                // ……再发布完成标志(等待者经对称转移被唤醒, 不在 resume 中读 Done).
                Promise.Done.store(true, std::memory_order_release);
                return NextHandle;
            }
            if (Promise.IsDetached.load(std::memory_order_relaxed)) {
                Handle.destroy();
            } else {
                // 无续体: 帧随后挂起于终点; Done 最后发布.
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

    infra::Task<T> get_return_object() noexcept;
    std::suspend_always initial_suspend() noexcept { return {}; }
    TaskPromiseBase::FinalAwaiter<TaskPromise> final_suspend() noexcept { return {}; }
    void return_value(T Item) { Value.setValue(std::move(Item)); }
};

template <>
struct TaskPromise<void> final : TaskPromiseBase {
    infra::Task<void> get_return_object() noexcept;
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
            // 首个续体使其永久挂起); failContract 先落盘消息再终止.
            failContract("Task 被多个消费者 co_await(单消费者契约)");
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
            failContract("Task 被多个消费者 co_await(单消费者契约)");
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

} // namespace infra::task
