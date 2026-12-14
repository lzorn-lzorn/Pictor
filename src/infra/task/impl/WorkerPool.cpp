//
// WorkerPool.cpp — work-stealing 线程池实现
//

#include <infra/task/WorkerPool.hpp>
#include <infra/task/impl/WorkStealingDeque.hpp>

#include <infra/common/Basic.hpp>
#include <infra/containers/MPMCQueue.hpp>
#include <infra/memory/MemoryAllocator.hpp>

#include <array>
#include <cassert>
#include <chrono>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

namespace infra::task {

inline constexpr size_t   WorkerPoolInjectorCapacity   = 8192;  // 全局 injector 容量(2 的幂)
inline constexpr size_t   WorkerPoolNamedQueueCapacity = 4096;  // 命名线程队列容量(2 的幂)
inline constexpr uint32_t WorkerPoolAgingThreshold     = 16;    // 低优先级被跳过后的强制取件阈值
inline constexpr uint32_t WorkerPoolNamedDrainBound    = 256;   // 单次 pumpNamed 排水上限(防活锁)
inline constexpr size_t   WorkerPoolTraceRingCapacity  = 1024;

/**
 * @brief 每 worker 的运行状态.
 * @note Owner 记录所属池: 多池并存时 submit/trySubmit/pumpNamed/tryExecuteOne
 *       经 TLS 指针 + Owner 归属校验区分"本池 worker"(入本地队列 / 记本池
 *       统计)与"他池 worker / 外部线程"(走 injector / HelperStats) —— 杜绝
 *       跨池提交串池本地队列、或按他池下标错写本池 Stats(可能越界).
 */
struct WorkerState {
    uint32_t          Index = 0;
    WorkerPool*       Owner = nullptr;   // 所属池(worker 循环启动时发布, 先于 TLS)
    WorkStealingDeque Local;
    TraceRing<WorkerPoolTraceRingCapacity> Trace;
    std::jthread      Thread;
};

/**
 * @brief 当前线程的 worker 状态(非 worker 线程为 nullptr). G- 前缀: 全局对象.
 */
inline thread_local WorkerState* GCurrentWorkerState = nullptr;

/**
 * @brief 谓词: 当前线程是否为某线程池的 worker(读 TLS; 定义见 WorkerPool.hpp
 *        声明, 供图执行等跨模块代码区分"池 worker"与"驱动线程").
 */
bool isOnAnyWorkerThread() noexcept {
    return GCurrentWorkerState != nullptr;
}

/**
 * @brief 非 worker 线程(主线程等)的追踪回退实例.
 */
inline thread_local TraceRing<WorkerPoolTraceRingCapacity> GExternalThreadTrace;

/**
 * @brief 当前时间(纳秒).
 */
[[nodiscard]] static uint64_t nowNanoseconds() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace infra::task

namespace infra {

/**
 * @brief 线程池实现(全部状态集中于 cpp, 头文件保持轻量).
 * @note 成员声明顺序即析构顺序(逆序): Workers 必须最后声明 —— 析构时
 *       jthread 最先 join 全部 worker, 保证 worker 退出(可能仍在触碰
 *       IdleSemaphore/Injectors/Stats)之后这些成员才被销毁.
 */
struct WorkerPool::Impl {
    Config Config;

    size_t WorkerCount = 0;
    std::unique_ptr<PerWorkerStats[]> Stats;

    // 全局 injector: 每优先级一条(MPMCQueue 槽位按 cell 序列同步, 值语义安全)
    std::array<MPMCQueue<Job, task::WorkerPoolInjectorCapacity>, 4> Injectors;
    std::array<std::atomic<uint32_t>, 4> SkipCounts{};

    // 命名线程队列: Any 槽位不用
    std::array<MPMCQueue<Job, task::WorkerPoolNamedQueueCapacity>, std::to_underlying(ENamedThread::Count)> NamedQueues;

    // 空闲唤醒信号: 每次入队 release 一次 —— 必须用大容量 counting_semaphore
    // (binary_semaphore 计数上限为 1, 计数已满时 release 违反前置条件, 属 UB;
    //  提交/唤醒风暴会破坏其计数, 表现为退出期间歇性崩溃).
    std::counting_semaphore<1u << 30> IdleSemaphore{0};

    PerWorkerStats HelperStats;             // 帮忙执行线程(主线程等)的统计
    std::atomic<uint32_t> StealCursor{0};   // 无本地队列线程的窃取轮转起点
    std::atomic<bool> IsStopping{false};

    // 定长 worker 数组(元素不可移动): 最后声明 → 析构时最先 join.
    std::unique_ptr<task::WorkerState[]> Workers;
};

WorkerPool::WorkerPool() = default;

bool WorkerPool::initialize(Config Config) {
    if (isInitialized()) {
        // TODO: 应该打日志
        // assert(false && "WorkerPool::initialize: 已初始化(不可重复调用)");
        return false;
    }

    ImplPtr = std::make_unique<Impl>();
    Impl& Impl = *ImplPtr;
    Impl.Config = Config;

    size_t const Hardware = std::thread::hardware_concurrency();
    size_t const Count = Config.WorkerCount != 0 ? Config.WorkerCount : std::max<size_t>(1, Hardware);
    Impl.WorkerCount = Count;
    Impl.Workers = std::unique_ptr<task::WorkerState[]>(new task::WorkerState[Count]());
    Impl.Stats = std::make_unique<PerWorkerStats[]>(Count);

    for (size_t Index = 0; Index < Count; ++Index) {
        task::WorkerState& State = Impl.Workers[Index];
        State.Index = static_cast<uint32_t>(Index);
        State.Thread = std::jthread([this, &State](std::stop_token Stop) {
            doWorkerLoop(State, Stop);
        });
    }
    return true;
}

WorkerPool::WorkerPool(Config Config) {
    (void)initialize(Config);
}

WorkerPool::~WorkerPool() {
    requestStop();
}

WorkerPool& WorkerPool::global() {
    // 有意泄漏的进程级单例: 避免静态析构顺序与分配器/追踪器的交互.
    // 注意: 必须以显式 Config 构造(默认构造函数是延迟模式, 不启动线程).
    static auto* const GPool = new WorkerPool(Config{});
    return *GPool;
}

size_t WorkerPool::getWorkerCount() const noexcept {
    return ImplPtr ? ImplPtr->WorkerCount : 0;
}

PerWorkerStats const& WorkerPool::getWorkerStats(size_t const WorkerIndex) const {
    assert(ImplPtr && "WorkerPool::getWorkerStats: 池未初始化");
    assert(WorkerIndex < ImplPtr->WorkerCount);
    return ImplPtr->Stats[WorkerIndex];
}

bool WorkerPool::trySubmit(Job Item, EPriority const Priority) {
    if (!isInitialized()) {
        return false;   // 未初始化(延迟模式): 池不可用, 拒绝提交
    }
    Impl& Impl = *ImplPtr;
    assert(std::to_underlying(Priority) < std::to_underlying(EPriority::Count) && "trySubmit: 优先级越界");
    // 硬校验: release 下误传越界优先级同样安全失败(不索引 Injectors[Count])
    if (std::to_underlying(Priority) >= std::to_underlying(EPriority::Count)) {
        return false;
    }
    if (Item.Invoke == nullptr || Impl.IsStopping.load(std::memory_order_relaxed)) {
        return false;
    }

    task::WorkerState* const Worker = task::GCurrentWorkerState;
    if (Worker != nullptr && Worker->Owner == this) {
        Worker->Local.push(Item);
        Impl.Stats[Worker->Index].LocalDepth.store(
            static_cast<uint32_t>(Worker->Local.size()), std::memory_order_relaxed);
        // 唤醒可能睡眠的窃取线程: 否则本地队列的任务最久闲置 2ms(睡眠周期)
        // 才被其它 worker 窃取, 抬高游戏引擎的尾部延迟.
        Impl.IdleSemaphore.release();
        return true;
    }
    // 外部线程 / 他池 worker: 一律走 injector, 绝不写他池 Stats 或串池本地队列.

    if (!Impl.Injectors[std::to_underlying(Priority)].tryPush(Item)) {
        return false;   // 非阻塞: 满即返回
    }
    Impl.IdleSemaphore.release();
    return true;
}

bool WorkerPool::submit(Job Item, EPriority const Priority) {
    if (!ImplPtr) {
        return false;   // 未初始化(延迟模式): 池不可用, 拒绝提交
    }
    Impl& Impl = *ImplPtr;
    assert(std::to_underlying(Priority) < std::to_underlying(EPriority::Count) && "submit: 优先级越界");
    // 硬校验: release 下误传越界优先级同样安全失败(不索引 Injectors[Count])
    if (std::to_underlying(Priority) >= std::to_underlying(EPriority::Count)) {
        return false;
    }
    if (Item.Invoke == nullptr || Impl.IsStopping.load(std::memory_order_relaxed)) {
        return false;
    }

    task::WorkerState* const Worker = task::GCurrentWorkerState;
    if (Worker != nullptr && Worker->Owner == this) {
        Worker->Local.push(Item);
        Impl.Stats[Worker->Index].LocalDepth.store(
            static_cast<uint32_t>(Worker->Local.size()), std::memory_order_relaxed);
        // 唤醒可能睡眠的窃取线程: 否则本地队列的任务最久闲置 2ms(睡眠周期)
        // 才被其它 worker 窃取, 抬高游戏引擎的尾部延迟.
        Impl.IdleSemaphore.release();
        return true;
    }
    // 外部线程 / 他池 worker: 一律走 injector(归属校验见 trySubmit 同款注释).
    // P0-8 修复: 停止检查移入重试循环且先于每次 tryPush —— 消除"通过检查后
    // 暂停、排空结束后才入队"的窗口(已接受的作业不会在排空后成为孤儿).
    auto& Queue = Impl.Injectors[std::to_underlying(Priority)];
    uint32_t Failures = 0;
    for (;;) {
        if (Impl.IsStopping.load(std::memory_order_relaxed)) {
            return false;
        }
        if (Queue.tryPush(Item)) {
            break;
        }
        if (Failures++ < 64) {
            relax();
        } else {
            std::this_thread::yield();
            Failures = 0;
        }
    }
    Impl.IdleSemaphore.release();
    return true;
}

bool WorkerPool::submitNamed(Job Item, ENamedThread const Thread) {
    if (!ImplPtr) {
        return false;   // 未初始化(延迟模式): 池不可用, 拒绝提交
    }
    Impl& Impl = *ImplPtr;
    assert(Thread != ENamedThread::Any && std::to_underlying(Thread) < std::to_underlying(ENamedThread::Count) &&
           "submitNamed: 命名线程越界");
    // 硬校验: release 下误传 Any/越界同样安全失败(不索引 NamedQueues[Count])
    if (Thread == ENamedThread::Any || std::to_underlying(Thread) >= std::to_underlying(ENamedThread::Count)) {
        return false;
    }
    if (Item.Invoke == nullptr || Impl.IsStopping.load(std::memory_order_relaxed)) {
        return false;
    }
    // P0-8: 停止检查先于每次 tryPush(同 submit).
    auto& Queue = Impl.NamedQueues[std::to_underlying(Thread)];
    uint32_t Failures = 0;
    for (;;) {
        if (Impl.IsStopping.load(std::memory_order_relaxed)) {
            return false;
        }
        if (Queue.tryPush(Item)) {
            break;
        }
        if (Failures++ < 64) {
            relax();
        } else {
            std::this_thread::yield();
            Failures = 0;
        }
    }
    Impl.IdleSemaphore.release();
    return true;
}

bool WorkerPool::tryPushNamed(Job Item, ENamedThread const Thread) noexcept {
    if (!ImplPtr) {
        return false;   // 未初始化(延迟模式): 池不可用, 拒绝提交
    }
    Impl& Impl = *ImplPtr;
    assert(Thread != ENamedThread::Any && std::to_underlying(Thread) < std::to_underlying(ENamedThread::Count) &&
           "tryPushNamed: 命名线程越界");
    // 硬校验: release 下误传 Any/越界同样安全失败(不索引 NamedQueues[Count])
    if (Thread == ENamedThread::Any || std::to_underlying(Thread) >= std::to_underlying(ENamedThread::Count)) {
        return false;
    }
    if (Item.Invoke == nullptr || Impl.IsStopping.load(std::memory_order_relaxed)) {
        return false;
    }
    if (!Impl.NamedQueues[std::to_underlying(Thread)].tryPush(Item)) {
        return false;   // 非阻塞: 满即返回(由调用方排空一次后重试)
    }
    Impl.IdleSemaphore.release();
    return true;
}

uint32_t WorkerPool::getNamedQueueApproxDepth(ENamedThread const Thread) const noexcept {
    if (!ImplPtr || Thread == ENamedThread::Any ||
        std::to_underlying(Thread) >= std::to_underlying(ENamedThread::Count)) {
        return 0;
    }
    return static_cast<uint32_t>(ImplPtr->NamedQueues[std::to_underlying(Thread)].getSize());
}

bool WorkerPool::isStopping() const noexcept {
    // 未初始化视为"不再接受新任务": 与停止态同语义, 使 CancellationPoint
    // 等依赖本谓词的收敛路径在延迟模式下同样安全.
    return ImplPtr == nullptr || ImplPtr->IsStopping.load(std::memory_order_relaxed);
}

void WorkerPool::pumpNamed(ENamedThread const Thread) {
    if (Thread == ENamedThread::Any) {
        return;
    }
    if (!ImplPtr) {
        return;   // 未初始化(延迟模式): 无队列可消费
    }
    Impl& Impl = *ImplPtr;
    auto& Queue = Impl.NamedQueues[std::to_underlying(Thread)];

    task::WorkerState* const Worker = task::GCurrentWorkerState;
    // 归属校验: 仅本池 worker 使用其本池统计; 他池 worker / 外部线程按
    // 帮忙执行线程计入 HelperStats(绝不按他池下标访问本池 Stats).
    PerWorkerStats& Stats = (Worker != nullptr && Worker->Owner == this)
        ? Impl.Stats[Worker->Index] : Impl.HelperStats;

    uint32_t Drained = 0;
    while (Drained < task::WorkerPoolNamedDrainBound) {
        std::optional<Job> const Item = Queue.tryPop();
        if (!Item) {
            break;
        }
        doRunJob(*Item, Stats);
        ++Drained;
    }
}

bool WorkerPool::tryExecuteOne() {
    if (!ImplPtr) {
        return false;   // 未初始化(延迟模式): 无可执行任务
    }
    Impl& Impl = *ImplPtr;
    task::WorkerState* const Worker = task::GCurrentWorkerState;
    // 归属校验: 仅本池 worker 使用本地队列与本池统计; 他池 worker / 外部
    // 线程按帮忙执行线程处理(HelperStats, 无本地队列).
    task::WorkerState* const Self =
        (Worker != nullptr && Worker->Owner == this) ? Worker : nullptr;
    PerWorkerStats& Stats = Self != nullptr ? Impl.Stats[Self->Index] : Impl.HelperStats;

    Job Item;

    // ① 本地 LIFO(数据最热; 仅本池 worker 有本地队列 —— 归属校验见上)
    if (Self != nullptr && Self->Local.pop(Item)) {
        Stats.LocalDepth.store(static_cast<uint32_t>(Self->Local.size()), std::memory_order_relaxed);
        doRunJob(Item, Stats);
        return true;
    }

    // ② 全局 injector(优先级 + aging 反饥饿)
    if (tryPopInjector(Item)) {
        doRunJob(Item, Stats);
        return true;
    }

    // ③ 窃取其他 worker
    if (trySteal(Item, Stats)) {
        doRunJob(Item, Stats);
        return true;
    }

    return false;
}

bool WorkerPool::tryPopInjector(Job& OutItem) {
    Impl& Impl = *ImplPtr;

    // 反饥饿: 连续被跳过超过阈值的低优先级队列强制取件
    for (uint32_t Priority = 0; Priority < 4; ++Priority) {
        if (Impl.SkipCounts[Priority].load(std::memory_order_relaxed) < task::WorkerPoolAgingThreshold) {
            continue;
        }
        std::optional<Job> const Item = Impl.Injectors[Priority].tryPop();
        Impl.SkipCounts[Priority].store(0, std::memory_order_relaxed);
        if (Item) {
            OutItem = *Item;
            return true;
        }
    }

    // 常规: 高优先级优先
    for (int32_t Priority = 3; Priority >= 0; --Priority) {
        auto& Queue = Impl.Injectors[Priority];
        if (Queue.isEmpty()) {
            Impl.SkipCounts[Priority].store(0, std::memory_order_relaxed);
            continue;
        }
        std::optional<Job> const Item = Queue.tryPop();
        if (Item) {
            Impl.SkipCounts[Priority].store(0, std::memory_order_relaxed);
            // 较低的非空队列记一次"被跳过"
            for (int32_t Lower = Priority - 1; Lower >= 0; --Lower) {
                if (!Impl.Injectors[Lower].isEmpty()) {
                    Impl.SkipCounts[Lower].fetch_add(1, std::memory_order_relaxed);
                }
            }
            OutItem = *Item;
            return true;
        }
    }
    return false;
}

bool WorkerPool::trySteal(Job& OutItem, PerWorkerStats& Stats) {
    Impl& Impl = *ImplPtr;
    size_t const Count = Impl.WorkerCount;
    if (Count == 0) {
        return false;
    }

    task::WorkerState* const ThreadWorker = task::GCurrentWorkerState;
    // 归属校验: 仅本池 worker 按自身下标轮转窃取并跳过自身; 他池 worker /
    // 外部线程按帮忙执行线程处理(StealCursor 轮转).
    task::WorkerState* const Self = (ThreadWorker != nullptr && ThreadWorker->Owner == this)
        ? ThreadWorker : nullptr;
    uint32_t const Start = Self != nullptr
        ? (Self->Index + 1) % Count
        : Impl.StealCursor.fetch_add(1, std::memory_order_relaxed) % Count;

    for (size_t Offset = 0; Offset < Count; ++Offset) {
        size_t const Victim = (Start + Offset) % Count;
        if (Self != nullptr && &Impl.Workers[Victim] == Self) {
            continue;
        }
        Stats.StealAttempts.fetch_add(1, std::memory_order_relaxed);
        if (Impl.Workers[Victim].Local.steal(OutItem)) {
            Stats.StealSuccesses.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

void WorkerPool::doRunJob(Job Item, PerWorkerStats& Stats) noexcept {
    TraceEvent Event;
    Event.Kind = ETraceEventKind::Begin;
    Event.TimestampNs = task::nowNanoseconds();
    getThreadLocalTrace().push(Event);

    Item.Invoke(Item.Data);   // noexcept 契约

    Event.Kind = ETraceEventKind::End;
    Event.TimestampNs = task::nowNanoseconds();
    getThreadLocalTrace().push(Event);

    Stats.ExecutedCount.fetch_add(1, std::memory_order_relaxed);
}

void WorkerPool::doWorkerLoop(task::WorkerState& State, std::stop_token Stop) noexcept {
    Impl& Impl = *ImplPtr;
    State.Owner = this;   // 归属发布必须先于 TLS 发布: 之后本线程的提交才被识别为本池 worker
    task::GCurrentWorkerState = &State;

    // 预热线程缓存(可选): worker 首次分配即命中, 消除运行期冷启动
    if (Impl.Config.EnablePrewarmThreadCache) {
        AllocatorWarmupPlan Plan;
        Plan.BlocksPerThreadCache = 8;
        (void)AllocatorFacade::warmupThreadCache(Plan);
    }

    uint32_t SpinBudget = Impl.Config.SpinCount;
    while (!Stop.stop_requested()) {
        if (tryExecuteOne()) {
            SpinBudget = Impl.Config.SpinCount;
            continue;
        }
        if (SpinBudget != 0) {
            --SpinBudget;
            relax();
            continue;
        }

        // 短自旋耗尽: 进入睡眠(定时唤醒轮询, 兼顾 stop 响应)
        PerWorkerStats& Stats = Impl.Stats[State.Index];
        Stats.ParkCount.fetch_add(1, std::memory_order_relaxed);
        auto const ParkStart = std::chrono::steady_clock::now();
        (void)Impl.IdleSemaphore.try_acquire_for(std::chrono::milliseconds(2));
        Stats.ParkDurationNs.fetch_add(
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - ParkStart).count()),
            std::memory_order_relaxed);
        SpinBudget = Impl.Config.SpinCount;
    }

    // 停止排空: 执行本 worker 本地队列中已接受的任务(owner 侧 pop;
    // 停止后 submit 一律拒绝, 本地队列只减不增).
    PerWorkerStats& Stats = Impl.Stats[State.Index];
    Job Item;
    while (State.Local.pop(Item)) {
        doRunJob(Item, Stats);
    }

    // 线程退出: 冲刷线程缓存(避免滞留块被钉住)
    AllocatorFacade::onThreadExit();
    task::GCurrentWorkerState = nullptr;
}

void WorkerPool::requestStop() noexcept {
    if (!ImplPtr) {
        return;
    }
    if (ImplPtr->IsStopping.exchange(true, std::memory_order_relaxed)) {
        return;
    }
    for (size_t Index = 0; Index < ImplPtr->WorkerCount; ++Index) {
        ImplPtr->Workers[Index].Thread.request_stop();
    }
    for (size_t Index = 0; Index < ImplPtr->WorkerCount; ++Index) {
        ImplPtr->IdleSemaphore.release();
    }

    // 排空语义: 执行 injector 与命名队列中已接受的任务(worker 各自排空
    // 本地队列) —— detached 协程帧不会泄漏; 排空期间的新提交被 IsStopping
    // 拒绝, 故本循环必然终止. 任务内提交失败由各层(CancellationPoint/
    // TaskGraph enqueue)按停止语义收敛.
    // @note 排空在调用 requestStop 的【当前线程】内联执行, 因此可能执行到
    //       Main 亲和任务(含图任务的 thunk —— 后者仅做 CAS 检查即退出,
    //       不会重跑已取消节点). 应避免在 worker / 无关线程上调用
    //       requestStop(引擎经主线程关闭, 属既有设计, 见 WorkerPool.hpp
    //       requestStop 的 @note).
    for (auto& Queue : ImplPtr->Injectors) {
        while (std::optional<Job> const Item = Queue.tryPop()) {
            if (Item->Invoke != nullptr) {
                Item->Invoke(Item->Data);
            }
        }
    }
    for (auto& Queue : ImplPtr->NamedQueues) {
        while (std::optional<Job> const Item = Queue.tryPop()) {
            if (Item->Invoke != nullptr) {
                Item->Invoke(Item->Data);
            }
        }
    }
    // P0-8 修复: 排空后【显式 join 全部 worker】再返回 —— ① 返回后不再有
    // 在途 worker, 已接受作业全部完成; ② 消除"worker 数组元素逆序析构 +
    // 逐元素 join 期间, 未 join 的低下标 worker 仍在窃取已析构高下标队列"
    // 的析构竞态(此后 jthread 的析构 join 均为空操作).
    for (size_t Index = 0; Index < ImplPtr->WorkerCount; ++Index) {
        if (ImplPtr->Workers[Index].Thread.joinable()) {
            ImplPtr->Workers[Index].Thread.join();
        }
    }
}

TraceRing<1024>& WorkerPool::getThreadLocalTrace() noexcept {
    if (task::GCurrentWorkerState != nullptr) {
        return task::GCurrentWorkerState->Trace;
    }
    return task::GExternalThreadTrace;
}

} // namespace infra
