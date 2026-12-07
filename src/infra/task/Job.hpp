#pragma once
// ============================================================================
// Job.hpp — 任务记录(线程池可执行单元)
// ============================================================================
//
// Job 是调度器的统一可执行单元(16 字节 POD):
//   * 函数式任务: fromCallable —— 闭包经引擎分配器池化(默认生命周期), 执行后归还;
//   * 协程任务:    fromCoroutine / fromDetachedCoroutine —— 零分配桥接.
//
// 契约:
//   * Invoke 必须 noexcept: 任务体不得抛出异常(异常构建下抛出即 terminate;
//     业务错误请经 std::expected<TaskError> 值通道返回);
//   * fromDetachedCoroutine 的协程必须自行终止(否则泄漏其协程帧).

#include <coroutine>
#include <cstdint>
#include <exception>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/TaskError.hpp>

namespace pictor::infra {

/**
 * @brief 任务模块保留的分配资源域(供 MemoryTracker 按域统计).
 * @note 与 ScratchResourceId(0xFFFFFF00)同区间的高位资源 id, 与默认 0 隔离.
 */
inline constexpr uint32_t TaskResourceId = 0xFFFFF100u;

/**
 * @brief 线程池统一可执行单元.
 * @note 平凡可拷贝; Data 指向任务负载, Invoke 执行并负责负载生命周期.
 */
struct Job {
    void* Data   = nullptr;
    void (*Invoke)(void*) noexcept = nullptr;

    /**
     * @brief 谓词: 是否有效任务.
     */
    [[nodiscard]] bool isValid() const noexcept { return Invoke != nullptr; }

    /**
     * @brief 从协程句柄构造任务(恢复即执行; 协程帧归 Task 对象所有).
     * @param Handle std::coroutine_handle<>  待恢复的协程.
     */
    [[nodiscard]] static Job fromCoroutine(std::coroutine_handle<> Handle) noexcept {
        return Job{Handle.address(), [](void* Raw) noexcept {
            std::coroutine_handle<>::from_address(Raw).resume();
        }};
    }

    /**
     * @brief 从协程句柄构造"分离"任务: 恢复执行, 任务在终点自毁协程帧.
     * @param Handle std::coroutine_handle<>  待恢复的协程.
     * @note 任务必须已 markDetached()(终点自毁), 并自行终止; 永不终止的分离
     *       协程即泄漏. 调用方必须已放弃该协程帧的所有权(Task::detach()).
     * @note resume() 返回后不得再触碰该句柄: 任务可能已在终点自毁帧
     *       (包括经其它 job 的对称转移完成的情形).
     */
    [[nodiscard]] static Job fromDetachedCoroutine(std::coroutine_handle<> Handle) noexcept {
        return Job{Handle.address(), [](void* Raw) noexcept {
            std::coroutine_handle<>::from_address(Raw).resume();
        }};
    }

    /**
     * @brief 从可调用对象构造任务(闭包池化分配, 执行后自动归还).
     * @tparam CallableType 可调用对象(无参数).
     * @param Func CallableType&&  任务体.
     * @param ErrorSink TaskError*  可选错误槽: 异常构建下任务体抛出时把
     *       异常转写为 TaskError 存入槽位(供需要值通道的调用方); 为空时
     *       任务体异常沿 noexcept 边界终止(与原契约一致).
     * @note 任务体在 invoke 时调用一次, 随后闭包被销毁并归还内存.
     *       闭包内存经 AllocatorFacade 默认生命周期分配, 执行线程释放 ——
     *       跨线程释放安全(ThreadCache 回流经 CentralPool::returnBatch 按
     *       span 分组归还属主分片).
     */
    template <typename CallableType>
        requires std::invocable<CallableType>
    [[nodiscard]] static Job fromCallable(CallableType&& Func, TaskError* ErrorSink = nullptr) {
        using StoredType = std::decay_t<CallableType>;
        struct Payload {
            StoredType Callable;
            TaskError* ErrorSink;
        };
        void* const Storage = AllocatorFacade::allocate(
            sizeof(Payload), alignof(Payload), TaskResourceId, false, false);
        try {
            return Job{new (Storage) Payload{StoredType(std::forward<CallableType>(Func)), ErrorSink},
                       [](void* Raw) noexcept {
                Payload* const Self = static_cast<Payload*>(Raw);
                struct CleanupGuard {
                    Payload* Ptr;
                    ~CleanupGuard() {
                        Ptr->~Payload();
                        AllocatorFacade::deallocate(Ptr, sizeof(Payload), alignof(Payload), TaskResourceId);
                    }
                } Guard{Self};
#if HAS_EXCEPTIONS
                try {
                    Self->Callable();
                } catch (std::exception const& Exception) {
                    if (Self->ErrorSink != nullptr) {
                        *Self->ErrorSink = makeScopeFailedError(Exception.what());
                    } else {
                        throw;   // 无错误槽: 沿 noexcept 边界终止(契约)
                    }
                } catch (...) {
                    // 非 std 异常(如 int / 自定义非标准类型)同样经错误槽收敛,
                    // 避免沿 noexcept 边界直接 terminate 而丢上下文.
                    if (Self->ErrorSink != nullptr) {
                        *Self->ErrorSink = makeScopeFailedError("task threw non-std exception");
                    } else {
                        throw;
                    }
                }
#else
                Self->Callable();
#endif
            }};
        } catch (...) {
            // placement-new 抛异常: 归还已分配内存, 不泄漏
            AllocatorFacade::deallocate(Storage, sizeof(Payload), alignof(Payload), TaskResourceId);
            throw;
        }
    }
};

static_assert(std::is_trivially_copyable_v<Job>);
static_assert(sizeof(Job) == 2 * sizeof(void*));

} // namespace pictor::infra
