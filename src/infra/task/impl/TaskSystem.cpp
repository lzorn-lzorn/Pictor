//
// TaskSystem.cpp — 任务系统统一入口实现
//

#include <infra/task/TaskSystem.hpp>

#include <infra/common/Basic.hpp>

#include <utility>

namespace infra::task {

/**
 * @brief 当前线程的命名线程身份(TLS; attachCurrentThread 写入).
 */
inline thread_local ENamedThread GCurrentNamedThread = ENamedThread::Any;

} // namespace infra::task

namespace infra {

namespace {

/** @brief 进程级扇出 Sink: 转发到单例入口. */
bool taskSystemSubmitTrampoline(void*, Job Item, EPriority Priority) noexcept {
    return TaskSystem::self().submit(Item, Priority);
}
bool taskSystemSubmitNamedTrampoline(void*, Job Item, ENamedThread Thread) noexcept {
    return TaskSystem::self().submitNamed(Item, Thread);
}
task::SchedulerSink GSystemSink{&taskSystemSubmitTrampoline, &taskSystemSubmitNamedTrampoline, nullptr};

void onTaskSuspendHook(ENamedThread Thread) noexcept { TaskSystem::self().notifyTaskSuspend(Thread); }
void onTaskResumeHook(ENamedThread Thread) noexcept { TaskSystem::self().notifyTaskResume(Thread); }

} // namespace

// ============================ 生命周期 =======================================

bool TaskSystem::initialize(TaskSystemConfig Config) {
    if (isInitialized() || IsStopping.load(std::memory_order_relaxed)) {
        return false;
    }
    if (!Pool.initialize(Config.Pool)) {
        return false;
    }
    NamedThreadIdleSleepUs = Config.NamedThreadIdleSleepUs;
    FiberOwnerThread = std::this_thread::get_id();   // Fiber 池由初始化线程独占管理
    FiberPool = std::make_unique<Fiber<TaskSystemFiberStackBytes>[]>(Config.FiberPoolCount);
    FreeFibers.reserve(Config.FiberPoolCount);
    for (uint32_t Index = 0; Index < Config.FiberPoolCount; ++Index) {
        FreeFibers.push_back(&FiberPool[Index]);   // 默认构造 = Empty
    }
    // 发布扇出 Sink 与命名线程挂起/恢复钩子(端口/取消点协议接入)
    task::GTaskSystemSink.store(&GSystemSink, std::memory_order_release);
    task::GNamedThreadSuspendHook.store(&onTaskSuspendHook, std::memory_order_release);
    task::GNamedThreadResumeHook.store(&onTaskResumeHook, std::memory_order_release);
    return true;
}

void TaskSystem::shutdown() noexcept {
    if (IsStopping.exchange(true, std::memory_order_relaxed)) {
        return;
    }
    for (auto& Record : NamedThreads) {                 // ① 自建命名线程停止
        if (Record.Thread && Record.Thread->joinable()) {
            Record.Thread->request_stop();
        }
    }
    for (auto& Record : NamedThreads) {                 // ② join(jthread 析构即 join)
        Record.Thread.reset();
        Record.State.store(0, std::memory_order_relaxed);
    }
    // P1 修复: 主池先于 Fiber 池回收 —— Pool.requestStop 现为完整生命周期
    // 屏障(排空 + 显式 join 全部 worker), 返回后不再有在途任务触碰引擎资源,
    // 此后才归还纤程池.
    Pool.requestStop();                                // ③ 主池排空 + join
    FreeFibers.clear();                                // ④ 纤程池归还(须均非 Running)
    FiberPool.reset();
}

void TaskSystem::requestStop() noexcept {
    if (Pool.isInitialized()) {
        Pool.requestStop();
    }
}

// ============================ 提交 ===========================================

bool TaskSystem::submit(Job Item, EPriority Priority) {
    return Pool.submit(Item, Priority);
}

bool TaskSystem::trySubmit(Job Item, EPriority Priority) {
    return Pool.trySubmit(Item, Priority);
}

bool TaskSystem::submitNamed(Job Item, ENamedThread Thread) {
    return Pool.submitNamed(Item, Thread);
}

bool TaskSystem::tryPushNamed(Job Item, ENamedThread Thread) noexcept {
    return Pool.tryPushNamed(Item, Thread);
}

// ============================ 顶层协程执行 ===================================

std::expected<void, TaskError> TaskSystem::runAndWait(
    Task<std::expected<void, TaskError>> Root) {
    if (!Pool.submit(Job::fromCoroutine(Root.getHandle()))) {
        return std::unexpected(makeScopeFailedError("task system not running"));
    }
    pumpUntilReady(Root);
    if (!Root.isReady()) {
        return std::unexpected(makeTimeoutError("task system wait interrupted"));
    }
    return Root.get();
}

// ============================ 命名线程 =======================================

void TaskSystem::attachCurrentThread(ENamedThread Thread) {
    assert(Thread != ENamedThread::Any && Thread != ENamedThread::Main &&
           "attachCurrentThread: 仅可挂接 Render/Rhi/Audio");
    assert(std::to_underlying(Thread) - 2 < TaskSystemNamedThreadSlots && "命名线程槽越界");
    task::GCurrentNamedThread = Thread;
    NamedThreads[std::to_underlying(Thread) - 2].State.store(
        static_cast<uint32_t>(ENamedThreadState::Idle), std::memory_order_relaxed);
}

void TaskSystem::detachCurrentThread(ENamedThread Thread) noexcept {
    if (std::to_underlying(Thread) - 2 < TaskSystemNamedThreadSlots) {
        NamedThreads[std::to_underlying(Thread) - 2].State.store(
            static_cast<uint32_t>(ENamedThreadState::Stopped), std::memory_order_relaxed);
    }
    task::GCurrentNamedThread = ENamedThread::Any;
}

bool TaskSystem::spawnNamedThread(ENamedThread Thread, std::function<void()> Hook) {
    assert(Thread != ENamedThread::Any && Thread != ENamedThread::Main &&
           "spawnNamedThread: 仅可自建 Render/Rhi/Audio");
    if (std::to_underlying(Thread) - 2 >= TaskSystemNamedThreadSlots) {
        return false;
    }
    NamedThreadRecord& Record = NamedThreads[std::to_underlying(Thread) - 2];
    if (Record.Thread) {
        return false;   // 已存在
    }
    uint32_t const IdleSleepUs = NamedThreadIdleSleepUs;
    Record.Thread.emplace([this, Thread, Hook = std::move(Hook), IdleSleepUs](std::stop_token Stop) {
        task::GCurrentNamedThread = Thread;
        NamedThreadRecord& Rec = NamedThreads[std::to_underlying(Thread) - 2];
        while (!Stop.stop_requested()) {
            if (Hook) {
                Hook();
            }
            pumpNamedThread();
            std::this_thread::sleep_for(std::chrono::microseconds(IdleSleepUs));
        }
        Rec.State.store(static_cast<uint32_t>(ENamedThreadState::Draining), std::memory_order_relaxed);
        pumpNamedThread();   // 退出前排空本线程队列
        task::GCurrentNamedThread = ENamedThread::Any;
    });
    return true;
}

void TaskSystem::pumpNamedThread() {
    ENamedThread const Thread = task::GCurrentNamedThread;
    // P1 修复: 未挂接命名线程时按主线程语义泵 Main 队列(帧循环/引导路径
    // 无需额外泵即可推进 Main 亲和作业); Main 亲和与命名驱动统一入口.
    if (Thread == ENamedThread::Any || Thread == ENamedThread::Main) {
        Pool.pumpNamed(ENamedThread::Main);
        return;
    }
    if (std::to_underlying(Thread) - 2 >= TaskSystemNamedThreadSlots) {
        return;
    }
    NamedThreadRecord& Record = NamedThreads[std::to_underlying(Thread) - 2];
    Record.State.store(static_cast<uint32_t>(ENamedThreadState::Pumping), std::memory_order_relaxed);
    Pool.pumpNamed(Thread);   // 有界排水(防活锁)
    Record.State.store(static_cast<uint32_t>(ENamedThreadState::Idle), std::memory_order_relaxed);
}

NamedThreadStatus TaskSystem::getNamedThreadStatus(ENamedThread Thread) const noexcept {
    NamedThreadStatus Status;
    if (std::to_underlying(Thread) - 2 >= TaskSystemNamedThreadSlots) {
        return Status;
    }
    NamedThreadRecord const& Record = NamedThreads[std::to_underlying(Thread) - 2];
    Status.State      = static_cast<ENamedThreadState>(Record.State.load(std::memory_order_relaxed));
    Status.Suspended  = Record.Suspended.load(std::memory_order_relaxed);
    Status.Executed   = Record.Executed.load(std::memory_order_relaxed);
    // P1 修复: 取真实队列深度(不再恒为 0).
    Status.QueueDepth = Pool.getNamedQueueApproxDepth(Thread);
    return Status;
}

void TaskSystem::notifyTaskSuspend(ENamedThread Thread) noexcept {
    if (std::to_underlying(Thread) - 2 < TaskSystemNamedThreadSlots) {
        NamedThreads[std::to_underlying(Thread) - 2].Suspended.fetch_add(1, std::memory_order_relaxed);
    }
}

void TaskSystem::notifyTaskResume(ENamedThread Thread) noexcept {
    if (std::to_underlying(Thread) - 2 < TaskSystemNamedThreadSlots) {
        auto& Record = NamedThreads[std::to_underlying(Thread) - 2];
        Record.Suspended.fetch_sub(1, std::memory_order_relaxed);
        Record.Executed.fetch_add(1, std::memory_order_relaxed);
    }
}

// ============================ Fiber 池 =======================================
// P1 修复(契约明确化): 空闲表由初始化线程独占管理 —— 获取/归还均须在其上
// 进行(debug 断言; 命名线程要使用纤程时, 由该线程经钩子移交所有权).

FiberBase* TaskSystem::acquireFiber() noexcept {
    assert(std::this_thread::get_id() == FiberOwnerThread &&
           "acquireFiber: 必须在初始化线程上管理纤程池");
    if (FreeFibers.empty()) {
        return nullptr;
    }
    FiberBase* const Fiber = FreeFibers.back();
    FreeFibers.pop_back();
    return Fiber;
}

void TaskSystem::releaseFiber(FiberBase& Fiber) noexcept {
    assert(std::this_thread::get_id() == FiberOwnerThread &&
           "releaseFiber: 必须在初始化线程上管理纤程池");
    assert(Fiber.getState() != FiberBase::EFiberState::Running &&
           Fiber.getState() != FiberBase::EFiberState::Suspended &&
           "releaseFiber: 不得归还 Running/Suspended 纤程");
    FreeFibers.push_back(&Fiber);
}

// ============================ 观测 ===========================================

PerWorkerStats const& TaskSystem::getWorkerStats(size_t const Index) const {
    return Pool.getWorkerStats(Index);
}

TraceRing<1024>& TaskSystem::getThreadLocalTrace() noexcept {
    return Pool.getThreadLocalTrace();
}

} // namespace infra
