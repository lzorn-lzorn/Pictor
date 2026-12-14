#pragma once
// ============================================================================
// WorkerPool.hpp — work-stealing 线程池
// ============================================================================
//
// 调度层: 每 worker 一个 Chase-Lev 本地双端队列(LIFO 缓存局部性), 外部提交
// 走全局 injector 队列(infra::MPMCQueue, 按优先级分 4 条 + aging 防饿死),
// NamedThread 亲和队列由对应线程消费(当前仅 Main 有驱动者: 由主循环 pumpNamed).
//
// 等待语义:
//   * worker 空闲时: 自旋 SpinCount 次 → 信号量睡眠(绝不忙等);
//   * 主线程等待: pumpNamed(Main) + tryExecuteOne 帮忙执行 + 短睡眠.
//
// 线程模型: worker 数量默认 = 硬件并发数; 命名线程只是"带亲和的队列",
// 任何线程(含主线程)都可经 tryExecuteOne 帮忙执行池内任务.

#include <atomic>
#include <cstdint>
#include <memory>
#include <stop_token>

#include <infra/task/Job.hpp>
#include <infra/task/TraceRing.hpp>

namespace infra {

namespace task {
    struct WorkerState;

    /**
     * @brief 谓词: 当前线程是否为某线程池的 worker 线程(读取任务模块 TLS).
     * @note 供图执行等跨模块代码区分"池 worker"与"驱动线程": 命名亲和队列
     *       的排空只能由驱动线程(非 worker)承担, 避免在 worker 上代行
     *       主线程独占的 Main 亲和任务.
     */
    [[nodiscard]] bool isOnAnyWorkerThread() noexcept;
}

/**
 * @brief 任务优先级(0..3, 数值越大优先级越高).
 */
enum class EPriority : uint8_t {
    Low      = 0,
    Normal   = 1,
    High     = 2,
    Critical = 3,
    Count    = 4,
};

/**
 * @brief 命名线程亲和.
 * @note Any 走 worker 池; Main 由主循环 pumpNamed 驱动; Render/Rhi/Audio
 *       队列已就位但当前无驱动者(接入对应线程后生效), 无驱动者时使用会停摆.
 */
enum class ENamedThread : uint8_t {
    Any    = 0,
    Main   = 1,
    Render = 2,
    Rhi    = 3,
    Audio  = 4,
    Count  = 5,
};

/**
 * @brief 每 worker 独立缓存行的统计(全部原子, 观测线程免锁读取).
 */
struct alignas(CacheLineSize) PerWorkerStats {
    std::atomic<uint64_t> ExecutedCount{0};    // 累计执行任务数
    std::atomic<uint64_t> StealAttempts{0};    // 窃取尝试次数
    std::atomic<uint64_t> StealSuccesses{0};   // 窃取成功次数
    std::atomic<uint64_t> ParkCount{0};        // 进入睡眠次数
    std::atomic<uint64_t> ParkDurationNs{0};   // 睡眠总时长(纳秒)
    std::atomic<uint64_t> UnparkCount{0};      // 被唤醒次数
    std::atomic<uint32_t> LocalDepth{0};       // 本地队列深度(近似)
    std::atomic<uint32_t> ExceptionCount{0};   // 任务异常计数(保留)
};

/**
 * @brief 线程池运行时配置.
 */
struct WorkerPoolConfig {
    size_t   WorkerCount              = 0;    // 0 = 硬件并发数
    bool     EnablePrewarmThreadCache = false; // worker 启动时预热线程缓存
    uint32_t SpinCount                = 64;   // 睡眠前的自旋预算
};

/**
 * @brief work-stealing 线程池.
 * @note 不可拷贝; 析构时停止派发并 join 全部 worker.
 * @note 默认构造为"延迟模式": 未初始化、不启动任何线程, 期间所有提交
 *       被拒绝、isStopping() 为 true; 经 initialize(Config) 启动后一次性
 *       生效(不可重复初始化, 停止后不可重启).
 */
class WorkerPool {
public:
    using Config = WorkerPoolConfig;

    /**
     * @brief 默认构造: 未初始化状态(延迟模式, 不启动任何 worker 线程).
     * @note 供"先创建成员/对象、后按解析出的配置启动"的引导流程使用;
     *       初始化前提交一律被拒绝, pumpNamed/tryExecuteOne 为无操作.
     * @note 定义位于 impl/WorkerPool.cpp(Impl 为不完整类型, 内联 defaulted
     *       构造会在使用点实例化 unique_ptr<Impl> 的析构清理路径).
     */
    WorkerPool();

    /**
     * @brief 构造线程池并立即启动 worker 线程.
     * @param Config Config  运行时配置.
     * @note 等价于默认构造后调用 initialize(Config).
     */
    explicit WorkerPool(Config Config);

    ~WorkerPool();

    WorkerPool(WorkerPool const&) = delete;
    WorkerPool& operator=(WorkerPool const&) = delete;

    /**
     * @brief 获取进程级默认线程池(惰性构造).
     * @note 有意泄漏的进程级单例: 永不析构 —— worker 永不 join、onThreadExit
     *       永不执行, 线程随进程退出而终止. 编辑器宿主/热重载等场景若需要
     *       可回收线程, 请自行持有 WorkerPool 实例而非使用本入口.
     */
    [[nodiscard]] static WorkerPool& global();

    /**
     * @brief 以给定配置启动线程池(延迟模式的唯一启动入口; 一次性).
     * @param Config Config  运行时配置(WorkerCount 为 0 时取硬件并发数).
     * @return bool  启动成功为 true; 已初始化(重复调用)时返回 false.
     * @note 须在首次提交之前调用(引导期单线程); 默认构造 + initialize
     *       支持"先创建池对象、后按解析结果设置配置"的延迟启动模式.
     */
    [[nodiscard]] bool initialize(Config Config);

    /**
     * @brief 谓词: 是否已初始化(已启动 worker 线程).
     */
    [[nodiscard]] bool isInitialized() const noexcept { return ImplPtr != nullptr; }

    /**
     * @brief worker 数量.
     * @return size_t  已启动的 worker 数; 未初始化时为 0.
     */
    [[nodiscard]] size_t getWorkerCount() const noexcept;

    /**
     * @brief 读取某 worker 的统计.
     * @param WorkerIndex size_t  下标(< getWorkerCount()).
     * @note 前置条件: 池已初始化(debug 断言).
     */
    [[nodiscard]] PerWorkerStats const& getWorkerStats(size_t WorkerIndex) const;

    /**
     * @brief 提交任务到全局 injector(按优先级分队列).
     * @param Item Job  任务.
     * @param Priority EPriority  优先级(须 < Count; 越界返回 false).
     * @return bool  已入队为 true; 越界、未初始化或停止中则丢弃并返回 false.
     * @note 阻塞式提交: 队列满时以 relax/yield 退避重试直到成功或停止.
     *       【本池】worker 线程(经 TLS 归属校验 Worker->Owner == this)上的
     *       提交直接入本地 WS-deque(LIFO 缓存局部性); 他池 worker 与外部
     *       线程一律走 injector —— 多池并存时提交绝不串池、绝不按他池
     *       下标写统计. 优先级维度仅作用于 injector 路径; 需要非阻塞语义
     *       请用 trySubmit.
     */
    bool submit(Job Item, EPriority Priority = EPriority::Normal);

    /**
     * @brief 非阻塞提交: 队列满或停止中立即返回 false.
     * @param Item Job  任务.
     * @param Priority EPriority  优先级(须 < Count; 越界返回 false).
     * @return bool  已入队为 true; 越界、未初始化或停止中为 false.
     * @note 与本池 worker 的归属校验同 submit: 仅本池 worker 入本地
     *       WS-deque, 其余线程(含他池 worker)走 injector.
     */
    bool trySubmit(Job Item, EPriority Priority = EPriority::Normal);

    /**
     * @brief 提交任务到命名线程队列.
     * @param Item Job  任务.
     * @param Thread ENamedThread  目标命名线程(须在 [Main, Audio]; Any/越界返回 false).
     * @return bool  已入队为 true; 越界、未初始化或停止中则丢弃并返回 false.
     * @note 阻塞式: 队列满时退避重试直到成功或停止 —— 若调用线程同时是该
     *       队列的唯一消费者, 请改用 tryPushNamed + 排空重试(见 TaskGraph
     *       的 Main 亲和入队路径), 避免消费者阻塞在自己负责排空的队列上.
     */
    bool submitNamed(Job Item, ENamedThread Thread);

    /**
     * @brief 非阻塞提交到命名线程队列: 队列满、未初始化或停止中立即返回 false.
     * @param Item Job  任务.
     * @param Thread ENamedThread  目标命名线程(须在 [Main, Audio]; Any/越界返回 false).
     * @return bool  已入队为 true.
     * @note 供图执行(Main 亲和节点)使用: 入队失败时调用方先 pumpNamed 排空
     *       一次再重试 —— 驱动线程既是提交者也是消费者, 不再因阻塞式提交
     *       死锁(大量 Main 根节点超过队列容量时超时检查仍可达).
     */
    bool tryPushNamed(Job Item, ENamedThread Thread) noexcept;

    /**
     * @brief 命名线程队列近似深度(观测用; 与 pumpNamed 的排水语义对应).
     */
    [[nodiscard]] uint32_t getNamedQueueApproxDepth(ENamedThread Thread) const noexcept;

    /**
     * @brief 驱动某命名线程队列(消费并执行, 有界排水防活锁).
     * @param Thread ENamedThread  目标命名线程.
     * @note 主线程等待语义: 循环中调用本函数 + tryExecuteOne.
     * @note 未初始化时为空操作(无队列可消费).
     * @note TLS 归属校验: 仅本池 worker 调用时计入其本池统计; 他池 worker
     *       与外部线程按帮忙执行线程计入 HelperStats(绝不按他池下标访问
     *       本池 Stats).
     */
    void pumpNamed(ENamedThread Thread);

    /**
     * @brief 尽力执行一个任务(worker 循环与"帮忙执行"共用).
     * @return bool  执行了一个任务为 true; 未初始化时为 false.
     * @note 顺序: 本地 LIFO → injector(优先级 + aging) → 窃取.
     * @note TLS 归属校验: 仅本池 worker 使用其本地队列与本池统计; 他池
     *       worker / 外部线程按帮忙执行线程处理(HelperStats + 窃取轮转).
     */
    bool tryExecuteOne();

    /**
     * @brief 谓词: 池是否不再接受新任务(未初始化或已进入停止状态).
     * @note 默认构造后未 initialize 时返回 true; 两种状态下提交类接口
     *       均返回 false, 依赖本谓词的收敛路径(CancellationPoint 等)在
     *       延迟模式下同样安全.
     */
    [[nodiscard]] bool isStopping() const noexcept;

    /**
     * @brief 停止派发并请求全部 worker 退出(析构亦调用).
     * @note 停止采用"排空"语义: 请求停止后把 injector/命名队列中已接受的
     *       任务逐一执行完毕(worker 亦排空各自的本地队列), 再 join 全部
     *       worker —— 已接受的 detached 协程帧不会泄漏, TaskScope 的 join
     *       不会因停止而永久挂起. 停止期间新提交一律被拒绝.
     *       worker 退出前冲刷线程缓存(AllocatorFacade::onThreadExit).
     * @note 排空在调用 requestStop 的线程上内联执行已接受的任务: 库自身各层
     *       (CancellationPoint/spawn/enqueueCore) 已按停止语义收敛, 但用户裸
     *       Job(fromCallable)若阻塞(等 IO/外部事件), 排空将无法返回,
     *       requestStop/~WorkerPool 会随之挂起 —— 用户任务必须可收敛.
     * @note 排空可能执行到 Main 亲和任务(含图任务的 thunk, 后者仅做 CAS
     *       检查即退出, 不会重跑已取消节点) —— 应避免在 worker / 无关线程
     *       上调用 requestStop(引擎经主线程关闭, 属既有设计).
     */
    void requestStop() noexcept;

    /**
     * @brief 当前线程的追踪环形缓冲(worker 为私有实例, 其余线程为共享回退实例).
     */
    [[nodiscard]] TraceRing<1024>& getThreadLocalTrace() noexcept;

private:
    struct Impl;

    /**
     * @brief worker 线程主循环.
     */
    void doWorkerLoop(task::WorkerState& State, std::stop_token Stop) noexcept;

    /**
     * @brief 执行单个任务并记录追踪事件.
     */
    void doRunJob(Job Item, PerWorkerStats& Stats) noexcept;

    /**
     * @brief 从 injector 取任务(优先级 + aging).
     */
    bool tryPopInjector(Job& OutItem);

    /**
     * @brief 从其他 worker 窃取任务.
     */
    bool trySteal(Job& OutItem, PerWorkerStats& Stats);

    std::unique_ptr<Impl> ImplPtr;
};

} // namespace infra
