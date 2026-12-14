#pragma once
// ============================================================================
// TaskSystem.hpp — 任务系统统一入口(伞形头 + 引擎侧唯一合法操作面)
// ============================================================================
//
// 本头文件兼具两个角色:
//   1. 伞形入口: 一个 include 获得任务系统全部公共 API;
//   2. 入口类 infra::TaskSystem: 持有执行资源(WorkerPool + 命名线程 + Fiber 池),
//      收敛全部合法操作 —— 提交 / 顶层协程执行 / 并行三原语 / 结构化作用域 /
//      依赖图 / 命名线程驱动 / Fiber / 观测 / 生命周期.
//
// 生命周期(引擎引导流程显式驱动, 非构造副作用):
//   引导期: self().initialize(Config);    运行期: 帧循环 pumpNamedThread();
//   关闭期: self().shutdown();            幂等; 命名线程排空 → 池排空 → join.
//
// 命名线程模型: 引擎自有线程经 attachCurrentThread 挂接(推荐); 亦可
// spawnNamedThread 自建. Fiber: 栈内嵌、池化复用, 用户态 resume/suspend 调度.

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <infra/task/Fiber.hpp>
#include <infra/task/FlowGraph.hpp>
#include <infra/task/Future.hpp>
#include <infra/task/Job.hpp>
#include <infra/task/Task.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/TaskGraph.hpp>
#include <infra/task/TaskScope.hpp>
#include <infra/task/TaskSystemCommon.hpp>
#include <infra/task/TraceRing.hpp>
#include <infra/task/WorkerPool.hpp>

namespace infra {

static_assert(TaskSystemNamedThreadSlots >= std::to_underlying(ENamedThread::Count) - 2,
              "TaskSystemNamedThreadSlots 必须容纳 Render/Rhi/Audio");

/**
 * @brief 命名线程运行状态(观测/调试用).
 */
enum class ENamedThreadState : uint8_t {
    Unused   = 0,   // 未接驱动者
    Pumping  = 1,   // 正在排空队列/执行亲和任务
    Idle     = 2,   // 已排空, 等待新任务
    Draining = 3,   // 关闭排空中
    Stopped  = 4,   // 驱动者已退出
};

/**
 * @brief 命名线程观测快照(全原子, 免锁读).
 */
struct NamedThreadStatus {
    ENamedThreadState State      = ENamedThreadState::Unused;
    uint32_t          QueueDepth = 0;   // 队列近似深度
    uint32_t          Suspended  = 0;   // 该线程队列提交且当前挂起等待的任务数
    uint64_t          Executed   = 0;   // 该线程累计执行任务数
};

class TaskSystem {
public:
    // ============================ 单例与生命周期 ============================
    [[nodiscard]] static TaskSystem& self() noexcept {
        static TaskSystem Instance;
        return Instance;
    }

    /** @brief 一次性启动(延迟模式: 先取单例、后按解析出的配置启动). */
    [[nodiscard]] bool initialize(TaskSystemConfig Config = {});

    /** @brief 幂等关闭: 命名线程排空 → Fiber 池归还 → 主池排空 → join. */
    void shutdown() noexcept;

    [[nodiscard]] bool isInitialized() const noexcept { return Pool.isInitialized(); }
    [[nodiscard]] bool isStopping()  const noexcept { return IsStopping.load(std::memory_order_relaxed); }

    // ============================ 执行资源 ============================
    /** @brief 主池访问(底层逃生舱; 高级操作请用本类方法). */
    [[nodiscard]] WorkerPool& pool() noexcept { return Pool; }

    // ============================ 提交 ============================
    bool submit(Job Item, EPriority Priority = EPriority::Normal);
    bool trySubmit(Job Item, EPriority Priority = EPriority::Normal);
    bool submitNamed(Job Item, ENamedThread Thread);
    bool tryPushNamed(Job Item, ENamedThread Thread) noexcept;

    // ============================ 顶层协程执行 ============================
    /**
     * @brief 顶层 Task 交给池, 主线程泵到完成并取回结果(引导/关闭期专用).
     * @note 不得在 worker 线程上调用(主线程等待语义).
     */
    [[nodiscard]] std::expected<void, TaskError> runAndWait(
        Task<std::expected<void, TaskError>> Root);

    /** @brief 泵到指定 Task 完成(不取结果; isReady 后调用方自行 get()). */
    template <typename T>
    void pumpUntilReady(Task<T>& Task,
                        std::stop_token Stop = {},
                        std::optional<std::chrono::milliseconds> Timeout = std::nullopt);

    // ============================ 并行三原语 ============================
    template <typename F>
        requires std::invocable<F, size_t>
    [[nodiscard]] Task<std::expected<void, TaskError>>
    parallelFor(size_t Count, F&& Func, size_t Grain = 0);

    /** @brief 异构任务一次并行发起, 结果经 Future<tuple<...>> 返回. */
    template <typename... Fn>
    [[nodiscard]] Future<std::tuple<std::invoke_result_t<std::decay_t<Fn>>...>>
    doParallelInvoke(Fn&&... Funcs);

    /** @brief 分块映射 + 树形归约(每块一个局部归约协程, 多线程并行). */
    template <typename T, typename FMap, typename FReduce>
        requires std::invocable<FMap, size_t> && std::invocable<FReduce, T, T>
    [[nodiscard]] Future<T> doParallelReduce(
        size_t Count, T Identity, FMap Map, FReduce Reduce, size_t Grain = 0);

    // ============================ 结构化并发 ============================
    /** @brief 作用域工厂(子任务调度到主池). */
    [[nodiscard]] TaskScope makeScope() { return TaskScope(Pool); }

    // ============================ 依赖图 ============================
    /** @brief 从图定义创建执行实例(帧图模式: 一次构造、每帧 doRunSync). */
    [[nodiscard]] FlowRun makeRun(FlowGraph const& Graph) { return FlowRun(Graph); }

    // ============================ 数据端口 ============================
    /** @brief 创建端口对(Promise 捕获本系统为完成扇出目的地). */
    template <typename T>
    [[nodiscard]] Promise<T> makePromise() { return Promise<T>(); }

    // ============================ 命名线程 ============================
    /** @brief 把当前线程挂接为命名线程驱动者(引擎自有线程用). */
    void attachCurrentThread(ENamedThread Thread);
    void detachCurrentThread(ENamedThread Thread) noexcept;

    /** @brief 由本系统自建命名线程(循环 = 钩子 + pumpNamedThread). */
    bool spawnNamedThread(ENamedThread Thread, std::function<void()> Hook = {});

    /** @brief 命名线程循环体(渲染钩子与泵的衔接点; 主线程每帧亦调用). */
    void pumpNamedThread();

    [[nodiscard]] NamedThreadStatus getNamedThreadStatus(ENamedThread Thread) const noexcept;

    // ============================ Fiber(有栈协程) ============================
    /**
     * @brief 从池中取一个空闲纤程(空池返回 nullptr; 用毕 releaseFiber 归还).
     */
    [[nodiscard]] FiberBase* acquireFiber() noexcept;

    /** @brief 归还纤程(须处于 Empty / Ready / Done; 不得归还 Running/Suspended). */
    void releaseFiber(FiberBase& Fiber) noexcept;

    /**
     * @brief 绑定入口并切入纤程, 直到它 suspend 或结束.
     * @return bool  纤程属于本池且已执行一轮为 true(非本池栈型返回 false).
     * @note 调度策略(何时 resume)由调用方决定 —— 建议挂在命名线程的钩子/泵
     *       循环中, 形成"线程上驻留多个纤程"的 M:N 调度.
     */
    template <typename F>
        requires std::invocable<std::decay_t<F>&>
    bool doRunFiber(FiberBase& Fiber, F&& Entry);

    // ============================ 观测 ============================
    [[nodiscard]] PerWorkerStats const& getWorkerStats(size_t Index) const;
    [[nodiscard]] TraceRing<1024>& getThreadLocalTrace() noexcept;

    // —— 内部钩子(端口/取消点协议经全局钩子回调; 公开供实现文件调用) ——
    void notifyTaskSuspend(ENamedThread Thread) noexcept;
    void notifyTaskResume(ENamedThread Thread) noexcept;

    // ============================ 停止 ============================
    void requestStop() noexcept;

    TaskSystem(TaskSystem const&)            = delete;
    TaskSystem(TaskSystem&&)                 = delete;
    TaskSystem& operator=(TaskSystem const&) = delete;
    TaskSystem& operator=(TaskSystem&&)      = delete;

private:
    TaskSystem() = default;
    ~TaskSystem() { shutdown(); }

    // —— 命名线程记录(定长, 下标 = ENamedThread - 2; 缓存行隔离) ——
    struct alignas(64) NamedThreadRecord {
        std::atomic<uint32_t>       State{0};        // ENamedThreadState 底层值
        std::atomic<uint32_t>       Suspended{0};    // 挂起等待恢复的任务数
        std::atomic<uint64_t>       Executed{0};
        std::optional<std::jthread> Thread;          // 仅自建线程持有
    };

    WorkerPool                                            Pool;            // 延迟模式, 先声明
    std::array<NamedThreadRecord, TaskSystemNamedThreadSlots> NamedThreads;
    std::unique_ptr<Fiber<TaskSystemFiberStackBytes>[]>   FiberPool;
    std::vector<FiberBase*>                               FreeFibers;      // 空闲栈(LIFO; 仅属主线程)
    std::thread::id                                       FiberOwnerThread; // Fiber 池管理线程(initialize 记录)
    std::atomic<bool>                                     IsStopping{false};
    uint32_t                                              NamedThreadIdleSleepUs = TaskSystemNamedThreadIdleSleepUs;
};

// ============================ 模板实现 ======================================

template <typename T>
void TaskSystem::pumpUntilReady(Task<T>& Task,
                                std::stop_token Stop,
                                std::optional<std::chrono::milliseconds> Timeout) {
    std::chrono::steady_clock::time_point const Deadline =
        Timeout.has_value() ? std::chrono::steady_clock::now() + *Timeout
                            : std::chrono::steady_clock::time_point::max();
    uint32_t SpinBudget = 64;
    while (!Task.isReady()) {
        if (Stop.stop_requested()) {
            break;
        }
        if (Timeout.has_value() && std::chrono::steady_clock::now() >= Deadline) {
            break;
        }
        Pool.pumpNamed(ENamedThread::Main);
        if (Pool.tryExecuteOne()) {
            SpinBudget = 64;
            continue;
        }
        if (SpinBudget != 0) {
            --SpinBudget;
            infra::relax();
            continue;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        SpinBudget = 64;
    }
}

template <typename F>
    requires std::invocable<F, size_t>
[[nodiscard]] Task<std::expected<void, TaskError>>
TaskSystem::parallelFor(size_t Count, F&& Func, size_t Grain) {
    // P0-6 修复: 转发到真实存在的按值入口 doParallelFor(不是不存在的老名字).
    return infra::doParallelFor(Pool, Count, std::forward<F>(Func), Grain);
}

template <typename... Fn>
[[nodiscard]] Future<std::tuple<std::invoke_result_t<std::decay_t<Fn>>...>>
TaskSystem::doParallelInvoke(Fn&&... Funcs) {
    using Results = std::tuple<std::invoke_result_t<std::decay_t<Fn>>...>;
    auto Storage = std::make_shared<Results>();
    auto Out = makePromise<Results>();
    Future<Results> Result = Out.getFuture();
    auto OutBackup = Out;   // 拒绝路径使用(Out 将被移入 Runner)

    // 取得所有调用对象的按值所有权(副本/移动), 惰性启动下无借用悬空.
    std::tuple<std::decay_t<Fn>...> FuncTuple(std::forward<Fn>(Funcs)...);
    auto Runner = [this, Storage = std::move(Storage), Out = std::move(Out),
                   FuncTuple = std::move(FuncTuple)]() mutable -> Task<void> {
        TaskScope Scope(Pool);
        [&]<size_t... I>(std::index_sequence<I...>) {
            ((Scope.spawn([Storage, Func = std::get<I>(FuncTuple)]() mutable
                          -> Task<std::expected<void, TaskError>> {
                std::get<I>(*Storage) = Func();
                co_return {};
            })), ...);
        }(std::make_index_sequence<sizeof...(Fn)>{});
        auto Join = co_await Scope.join();
        if (!Join) {
            (void)Out.setError(Join.error());
        } else {
            (void)Out.setValue(std::move(*Storage));
        }
        co_return;
    };

    // P0-6 修复: markDetached/getHandle/detach 必须作用于【Task】而非 lambda.
    Task<void> RunnerTask = Runner();
    RunnerTask.markDetached();
    if (!Pool.submit(Job::fromDetachedCoroutine(RunnerTask.getHandle()))) {
        (void)OutBackup.setError(makeScopeFailedError("doParallelInvoke: pool rejected runner"));
    } else {
        std::move(RunnerTask).detach();
    }
    return Result;
}

template <typename T, typename FMap, typename FReduce>
    requires std::invocable<FMap, size_t> && std::invocable<FReduce, T, T>
[[nodiscard]] Future<T> TaskSystem::doParallelReduce(
    size_t Count, T Identity, FMap Map, FReduce Reduce, size_t Grain) {
    auto Out = makePromise<T>();
    Future<T> Result = Out.getFuture();
    auto OutBackup = Out;   // 拒绝路径使用(Out 将被移入 Runner)
    if (Count == 0) {
        (void)Out.setValue(std::move(Identity));
        return Result;
    }
    size_t const Workers   = std::max<size_t>(1, Pool.getWorkerCount());
    size_t const GrainSize = Grain != 0 ? Grain : std::max<size_t>(1, Count / (Workers * 4));
    size_t const Chunks    = Count / GrainSize + (Count % GrainSize != 0 ? 1 : 0);

    auto Runner = [this, Out = std::move(Out), Identity = std::move(Identity),
                   Map = std::move(Map), Reduce = std::move(Reduce),
                   Count, Chunks, GrainSize]() mutable -> Task<void> {
        std::vector<Future<T>> Partials;
        Partials.reserve(Chunks);
        for (size_t Chunk = 0; Chunk < Chunks; ++Chunk) {
            size_t const Begin = Chunk * GrainSize;
            size_t const End   = std::min(Count, Begin + GrainSize);
            auto P = makePromise<T>();
            Partials.push_back(P.getFuture());
            auto PBackup = P;   // 拒绝路径使用(P 将被移入 Item)
            auto Item = [Begin, End, Map, Reduce, Identity, P = std::move(P)]() mutable -> Task<void> {
                T Acc = Identity;
                for (size_t I = Begin; I < End; ++I) {
                    Acc = Reduce(std::move(Acc), Map(I));
                }
                (void)P.setValue(std::move(Acc));
                co_return;
            };
            Task<void> ItemTask = Item();
            ItemTask.markDetached();
            if (!Pool.submit(Job::fromDetachedCoroutine(ItemTask.getHandle()))) {
                (void)PBackup.setError(makeScopeFailedError("doParallelReduce: pool rejected chunk"));
                (void)Out.setError(makeScopeFailedError("doParallelReduce: pool rejected chunk"));
                co_return;
            }
            std::move(ItemTask).detach();
        }
        // 树形归约: 每层两两合并, 直到根
        while (Partials.size() > 1) {
            std::vector<Future<T>> Next;
            Next.reserve((Partials.size() + 1) / 2);
            for (size_t I = 0; I < Partials.size(); I += 2) {
                if (I + 1 >= Partials.size()) {
                    Next.push_back(Partials[I]);
                    break;
                }
                auto P = makePromise<T>();
                Next.push_back(P.getFuture());
                auto PBackup = P;   // 拒绝路径使用(P 将被移入 Node)
                auto Node = [Reduce, A = Partials[I], B = Partials[I + 1], P = std::move(P)]() mutable -> Task<void> {
                    auto Left  = co_await A;
                    if (!Left)  { (void)P.setError(Left.error());  co_return; }
                    auto Right = co_await B;
                    if (!Right) { (void)P.setError(Right.error()); co_return; }
                    (void)P.setValue(Reduce(std::move(*Left), std::move(*Right)));
                    co_return;
                };
                Task<void> NodeTask = Node();
                NodeTask.markDetached();
                if (!Pool.submit(Job::fromDetachedCoroutine(NodeTask.getHandle()))) {
                    (void)PBackup.setError(makeScopeFailedError("doParallelReduce: pool rejected reduce node"));
                    (void)Out.setError(makeScopeFailedError("doParallelReduce: pool rejected reduce node"));
                    break;
                }
                std::move(NodeTask).detach();
            }
            Partials = std::move(Next);
        }
        auto Root = co_await Partials.front();
        if (!Root) {
            (void)Out.setError(Root.error());
        } else {
            (void)Out.setValue(std::move(*Root));
        }
        co_return;
    };

    Task<void> RunnerTask = Runner();
    RunnerTask.markDetached();
    if (!Pool.submit(Job::fromDetachedCoroutine(RunnerTask.getHandle()))) {
        (void)OutBackup.setError(makeScopeFailedError("doParallelReduce: pool rejected runner"));
    } else {
        std::move(RunnerTask).detach();
    }
    return Result;
}

template <typename F>
    requires std::invocable<std::decay_t<F>&>
bool TaskSystem::doRunFiber(FiberBase& Target, F&& Entry) {
    auto* const Typed = dynamic_cast<Fiber<TaskSystemFiberStackBytes>*>(&Target);
    if (Typed == nullptr) {
        return false;   // 非本池栈型
    }
    Typed->reset(std::forward<F>(Entry));
    Typed->resume();
    return true;
}

} // namespace infra
