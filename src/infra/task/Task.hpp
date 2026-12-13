#pragma once
// ============================================================================
// Task.hpp — C++20 协程任务(公开接口)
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
// 分配: 协程帧经 AllocatorFacade(默认生命周期的线程缓存)分配, 零系统堆;
//       帧的释放时机是 Task 析构(h.destroy()), 而非 final_suspend.
//
// 错误: 异常构建下捕获的异常在 await_resume 重新抛出; 无异常构建下
//       unhandled_exception 直接终止(基础设施错误), 业务错误请使用
//       Task<std::expected<T, TaskError>> 值通道.
//
// 内部实现(promise / awaiter / 完成哨兵 / 契约 fatal)位于 impl/TaskImpl.hpp,
// 命名空间 infra::task, 不对外暴露.

#include <atomic>
#include <cassert>
#include <coroutine>
#include <utility>

#include <infra/task/impl/TaskImpl.hpp>

namespace infra {

/**
 * @brief 惰性启动、单消费者、可移动的协程任务.
 * @tparam T 返回值类型(Task<void> 无返回值).
 * @note 只能移动后 co_await(co_await std::move(Task)); 析构仅允许于
 *       "已完成"或"从未启动"状态(挂起中销毁会悬空其续体, debug 断言).
 */
template <typename T>
class Task {
public:
    using promise_type = task::TaskPromise<T>;

    Task() noexcept = default;
    explicit Task(std::coroutine_handle<promise_type> Handle) noexcept : Handle(Handle) {}

    Task(Task&& Other) noexcept : Handle(std::exchange(Other.Handle, nullptr)) {}
    Task& operator=(Task&& Other) noexcept {
        if (this != &Other) {
            if (Handle) {
                Handle.destroy();
            }
            Handle = std::exchange(Other.Handle, nullptr);
        }
        return *this;
    }
    Task(Task const&) = delete;
    Task& operator=(Task const&) = delete;

    ~Task() {
        if (Handle) {
            assert((Handle.promise().Done.load(std::memory_order_relaxed) ||
                    !Handle.promise().Started.load(std::memory_order_relaxed)) &&
                   "Task 只能在完成后(或从未启动时)销毁: 挂起中销毁会悬空其续体");
            Handle.destroy();
        }
    }

    /**
     * @brief 谓词: 是否持有协程.
     */
    explicit operator bool() const noexcept { return Handle != nullptr; }

    /**
     * @brief 谓词: 是否已完成(可无阻塞读取结果).
     * @note 仅保证结果值已发布可读; 不作为跨线程销毁帧的依据 —— 销毁须在
     *       co_await(await_resume) 返回之后或任务从未启动时进行.
     */
    [[nodiscard]] bool isReady() const noexcept {
        return Handle != nullptr && Handle.promise().Done.load(std::memory_order_acquire);
    }

    /**
     * @brief 非协程侧取结果(前置条件: isReady()).
     * @return T  任务返回值(移出); 异常构建下任务内异常在此重新抛出.
     * @note 供 TaskSystem::runAndWait 等主线程引导路径使用; 值取走即空,
     *       同一 Task 只允许取一次.
     */
    [[nodiscard]] T get() {
        assert(Handle != nullptr && isReady() && "Task::get: 任务未完成");
        task::TaskPromise<T>& Promise = Handle.promise();
#if HAS_EXCEPTIONS
        if (Promise.Exception) {
            std::rethrow_exception(Promise.Exception);
        }
#endif
        if constexpr (std::is_void_v<T>) {
            return;
        } else {
            return Promise.Value.takeValue();
        }
    }

    /**
     * @brief 获取类型擦除的协程句柄(供调度器桥接, 如 Job::fromCoroutine).
     */
    [[nodiscard]] std::coroutine_handle<> getHandle() const noexcept {
        return Handle ? std::coroutine_handle<>(Handle) : std::coroutine_handle<>();
    }

    /**
     * @brief 标记为分离任务: 终点自毁协程帧(须在任务被调度前调用).
     * @note 与 detach() 配合: 标记 → 提交 → 放弃所有权.
     */
    Task& markDetached() & noexcept {
        if (Handle) {
            Handle.promise().IsDetached.store(true, std::memory_order_release);
        }
        return *this;
    }

    /**
     * @brief 放弃所有权: 句柄移交调度器, 本对象不再销毁协程帧.
     * @note 须先 markDetached() 并配合 Job::fromDetachedCoroutine(任务自毁);
     *       未提交即 detach 会泄漏帧.
     */
    void detach() && noexcept { Handle = nullptr; }

    /**
     * @brief 单消费者等待: 移动后 co_await, 内联启动未启动任务.
     */
    task::TaskAwaiter<T> operator co_await() && noexcept { return task::TaskAwaiter<T>(Handle); }
    task::TaskAwaiter<T> operator co_await() & = delete;

private:
    std::coroutine_handle<promise_type> Handle = nullptr;
};

} // namespace infra

namespace infra::task {

template <typename T>
inline infra::Task<T> TaskPromise<T>::get_return_object() noexcept {
    return infra::Task<T>(std::coroutine_handle<TaskPromise>::from_promise(*this));
}

inline infra::Task<void> TaskPromise<void>::get_return_object() noexcept {
    return infra::Task<void>(std::coroutine_handle<TaskPromise>::from_promise(*this));
}

} // namespace infra::task
