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

namespace pictor::infra {

namespace task { struct WorkerState; }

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
    size_t   WorkerCount        = 0;    // 0 = 硬件并发数
    bool     PrewarmThreadCache = false; // worker 启动时预热线程缓存
    uint32_t SpinCount          = 64;   // 睡眠前的自旋预算
};

/**
 * @brief work-stealing 线程池.
 * @note 不可拷贝; 析构时停止派发并 join 全部 worker.
 */
class WorkerPool {
public:
    using Config = WorkerPoolConfig;

    /**
     * @brief 构造线程池并启动 worker 线程.
     * @param Config Config  运行时配置.
     */
    explicit WorkerPool(Config Config = {});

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
     * @brief worker 数量.
     */
    [[nodiscard]] size_t getWorkerCount() const noexcept;

    /**
     * @brief 读取某 worker 的统计.
     * @param WorkerIndex size_t  下标(< getWorkerCount()).
     */
    [[nodiscard]] PerWorkerStats const& getWorkerStats(size_t WorkerIndex) const;

    /**
     * @brief 提交任务到全局 injector(按优先级分队列).
     * @param Item Job  任务.
     * @param Priority EPriority  优先级(须 < Count; 越界返回 false).
     * @return bool  已入队为 true; 越界或停止中则丢弃并返回 false.
     * @note 阻塞式提交: 队列满时以 relax/yield 退避重试直到成功或停止.
     *       worker 线程上的提交直接入本地 WS-deque(LIFO 缓存局部性),
     *       优先级维度仅作用于外部(非 worker)提交; 需要非阻塞语义请用
     *       trySubmit.
     */
    bool submit(Job Item, EPriority Priority = EPriority::Normal);

    /**
     * @brief 非阻塞提交: 队列满或停止中立即返回 false.
     * @param Item Job  任务.
     * @param Priority EPriority  优先级(须 < Count; 越界返回 false).
     * @return bool  已入队为 true; 越界/停止中为 false.
     * @note worker 线程上的提交与 submit 同样走本地 WS-deque.
     */
    bool trySubmit(Job Item, EPriority Priority = EPriority::Normal);

    /**
     * @brief 提交任务到命名线程队列.
     * @param Item Job  任务.
     * @param Thread ENamedThread  目标命名线程(须在 [Main, Audio]; Any/越界返回 false).
     * @return bool  已入队为 true; 越界或停止中则丢弃并返回 false.
     */
    bool submitNamed(Job Item, ENamedThread Thread);

    /**
     * @brief 驱动某命名线程队列(消费并执行, 有界排水防活锁).
     * @param Thread ENamedThread  目标命名线程.
     * @note 主线程等待语义: 循环中调用本函数 + tryExecuteOne.
     */
    void pumpNamed(ENamedThread Thread);

    /**
     * @brief 尽力执行一个任务(worker 循环与"帮忙执行"共用).
     * @return bool  执行了一个任务为 true.
     * @note 顺序: 本地 LIFO → injector(优先级 + aging) → 窃取.
     */
    bool tryExecuteOne();

    /**
     * @brief 谓词: 池是否已进入停止状态(停止后提交一律被拒绝).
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
     */
    void requestStop() noexcept;

    /**
     * @brief 当前线程的追踪环形缓冲(worker 为私有实例, 其余线程为共享回退实例).
     */
    [[nodiscard]] TraceRing<1024>& threadLocalTrace() noexcept;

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

    std::unique_ptr<Impl> Impl_;
};

} // namespace pictor::infra
