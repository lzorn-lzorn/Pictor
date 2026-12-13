#pragma once
// ============================================================================
// Job.hpp — 任务记录(线程池可执行单元)
// ============================================================================
//
// Job 是调度器的统一可执行单元(16 字节 POD):
//   * 函数式任务: fromCallable —— 闭包经引擎分配器池化(默认生命周期),
//     恰好执行一次、闭包恰好析构一次; 重复提交(含拷贝出的副本)是安全的
//     空操作(认领协议, 外壳内存保留至资源域退出时整域回收);
//   * 协程任务:    fromCoroutine / fromDetachedCoroutine —— 零分配桥接.
//
// 契约:
//   * Invoke 必须 noexcept: 任务体不得抛出异常(异常构建下抛出即 terminate;
//     业务错误请经 std::expected<TaskError> 值通道返回);
//   * fromDetachedCoroutine 的协程必须自行终止(否则泄漏其协程帧).

#include <coroutine>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <type_traits>
#include <utility>

#include <infra/common/Exception.hpp>
#include <infra/memory/MemoryAllocator.hpp>
#include <infra/task/TaskError.hpp>

namespace infra {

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
     * @brief 从可调用对象构造任务(闭包池化分配, 恰好执行一次).
     * @tparam CallableType 可调用对象(无参数).
     * @param Func CallableType&&  任务体.
     * @param ErrorSink TaskError*  可选错误槽: 异常构建下任务体抛出时把
     *       异常转写为 TaskError 存入槽位(供需要值通道的调用方); 为空时
     *       任务体异常沿 noexcept 边界终止(与原契约一致).
     * @note ErrorSink 同步契约: 槽位由【执行线程】在任务体执行结束后写入,
     *       与调用方读取之间【无内置同步】—— 调用方必须先观察到"任务已
     *       执行完毕"(经任务完成信号 / join 等自行建立的 happens-before)
     *       再读取槽位, 否则构成数据竞争(TaskError 内含 std::string).
     *       当前引擎尚无携带 ErrorSink 的调用方, 属预留通道.
     * @return Job  可重复提交的票据: 同一 Job(或它的平凡拷贝)被提交多次时,
     *        任务体仍恰好执行一次, 其余进入均为安全空操作.
     * @note 重复提交安全: 载荷内置原子认领标志, 首个进入者认领并执行,
     *       重复/迟到票据只做一次原子认领检查即返回 —— 绝不触碰已析构
     *       的闭包, 不存在重复执行、重复析构与 double-deallocate.
     * @note 外壳保留: 认领检查必须对任意迟到的副本落在存活内存上, 因此
     *       外壳内存不在执行线程归还, 而是随 TaskResourceId 资源域在
     *       进程/引擎退出时整域回收(内存追踪器可见为滞留, 属有意保留).
     *       该代价换来平凡可拷贝 Job 的重复提交安全; 高频任务路径请使用
     *       协程 Task/TaskScope(帧独立释放), fromCallable 定位为引导期
     *       与低频路径.
     */
    template <typename CallableType>
        requires std::invocable<CallableType>
    [[nodiscard]] static Job fromCallable(CallableType&& Func, TaskError* ErrorSink = nullptr) {
        using StoredType = std::decay_t<CallableType>;
        struct Payload {
            std::atomic<uint32_t> Claimed{0};   // 恰好一次认领标志(位于闭包之前)
            StoredType Callable;
            TaskError* ErrorSink;
        };
        void* const Storage = AllocatorFacade::allocate(sizeof(Payload), alignof(Payload), TaskResourceId, false, false);
        try {
            return Job{
                new (Storage) Payload {
                           .Callable  = StoredType(std::forward<CallableType>(Func)),
                           .ErrorSink = ErrorSink
                        },
                [](void* Raw) noexcept {
                    Payload* const Self = static_cast<Payload*>(Raw);
                    // 恰好一次: 首个进入者认领; 重复/迟到票据直接返回, 除认领
                    // 标志外不解引用任何载荷字段(闭包可能已被就地析构).
                    if (Self->Claimed.exchange(1, std::memory_order_acq_rel) != 0) {
                        return;
                    }
#if HAS_EXCEPTIONS
                    try {
                        Self->Callable();
                    } catch (std::exception const& Exception) {
                        if (Self->ErrorSink != nullptr) {
                            *Self->ErrorSink = makeScopeFailedError(Exception.what());
                        } else {
                            // 无错误槽: 契约要求沿 noexcept 边界终止进程. 直接 throw;
                            // 会触发 MSVC C4297, 改用显式 terminate 并保留异常上下文.
                            std::fprintf(stderr, "[infra:task] 任务异常且无错误槽, 终止进程: %s\n", Exception.what());
                            std::terminate();
                        }
                    } catch (...) {
                        // 非 std 异常(如 int / 自定义非标准类型)同样经错误槽收敛,
                        // 无错误槽时与上分支一致显式终止(保留原 noexcept 边界语义).
                        if (Self->ErrorSink != nullptr) {
                            *Self->ErrorSink = makeScopeFailedError("task threw non-std exception");
                        } else {
                            std::fprintf(stderr, "[infra:task] 任务抛出非 std 异常且无错误槽, 终止进程\n");
                            std::terminate();
                        }
                    }
#else
                    Self->Callable();
#endif
                    // 闭包由认领者就地析构(资源恰好释放一次); 外壳本身不在此
                    // 归还 —— 见 @note 外壳保留.
                    Self->Callable.~StoredType();
                }
            }; // Job Over
        } catch (...) {
            // placement-new 抛异常: 票据尚未发布, 归还已分配内存, 不泄漏
            AllocatorFacade::deallocate(Storage, sizeof(Payload), alignof(Payload), TaskResourceId);
            throw;
        }
    }
};

static_assert(std::is_trivially_copyable_v<Job>);
static_assert(sizeof(Job) == 2 * sizeof(void*));

} // namespace infra
