#pragma once
// ============================================================================
// FlowGraph.hpp — 协程数据流依赖图(公开接口)
// ============================================================================
//
// 依赖即数据: 节点是 Task 协程, 边是数据端口(Future/Promise). 节点经
// NodeContext 按下标取输入(多消费者 await)与输出(单生产者 set). 全部节点
// 在每轮执行开始时急切创建并入队, 未就绪输入处挂起(Suspended), 生产者完成
// 端口时扇出唤醒 —— 同一 worker 线程上多路复用多个挂起中的节点协程.
//
// 失败/取消: 节点失败 → 其全部未完成输出端口置 Error 并扇出; 下游 await
// 返回错误后逐级收敛. 外部 stop/超时 → 全部未完成端口置 Cancelled, 挂起
// 节点经扇出被唤醒并以 Cancelled 收敛(非抢占: 永不返回的 Running 节点仍阻塞).
//
// 构建期校验: 端口类型一致(类型戳)/ 输入接线完备 / 无环(Kahn).
// 帧图模式: FlowGraph 一次构建跨帧共享; FlowRun 每次执行原位重建端口状态.

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <infra/task/Future.hpp>
#include <infra/task/Task.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace infra {

namespace task {
struct FlowRunCore;
struct FlowStorage;
void flowNodeThunk(void* Raw) noexcept;

/**
 * @brief 每节点运行期数据(输入/输出端口状态视图; 图内核在每轮执行时重建).
 */
struct FlowNodeRunData {
    std::vector<std::shared_ptr<FutureStateBase>> Inputs;    // [数据..., 信号...]
    std::vector<std::shared_ptr<FutureStateBase>> Outputs;   // [数据..., 信号...]
    uint32_t     DataInputCount = 0;
    void*        JobData        = nullptr;    // FlowJobData*(恢复经节点 thunk)
    EPriority    Priority       = EPriority::Normal;
    ENamedThread Affinity       = ENamedThread::Any;
};
}

/**
 * @brief 节点执行状态.
 */
enum class EFlowNodeState : uint8_t {
    Idle      = 0,   // 已入队未开始
    Running   = 1,   // 正在某线程上推进
    Suspended = 2,   // 挂在端口上等待数据
    Done      = 3,   // 成功完成(全部数据输出已设置)
    Failed    = 4,   // 失败(输出端口已置错并扇出)
    Cancelled = 5,   // 被取消(经端口取消收敛)
};

/**
 * @brief 图内协程的端口视图: co_await 恢复经节点 thunk(带回节点状态机).
 */
template <typename T>
struct NodePort {
    Future<T>  Port;
    void*      ResumeData  = nullptr;
    void (*ResumeInvoke)(void*) noexcept = nullptr;
    EPriority  Priority    = EPriority::Normal;
    ENamedThread Affinity  = ENamedThread::Any;

    [[nodiscard]] task::FutureAwaiter<T> operator co_await() const noexcept {
        return task::FutureAwaiter<T>{Port.State, Priority, Affinity, ResumeData, ResumeInvoke};
    }
};

/**
 * @brief 节点执行上下文(统一签名 NodeFn 的入口).
 */
struct NodeContext {
    void*         User = nullptr;
    std::stop_token Stop;
    task::FlowNodeRunData const* Run = nullptr;

    /** @brief 取第 Slot 个数据输入端口(多消费者 await). */
    template <typename T>
    [[nodiscard]] NodePort<T> getInput(size_t Slot) const;

    /** @brief 取第 Slot 个信号输入端口(dependOn 边; await 等待上游完成). */
    [[nodiscard]] NodePort<void> getSignalInput(size_t Slot) const;

    /** @brief 取第 Slot 个数据输出端口(恰好一次 set). */
    template <typename T>
    [[nodiscard]] Promise<T> getOutput(size_t Slot) const;

    [[nodiscard]] std::stop_token getStopToken() const noexcept { return Stop; }
};

using NodeFn = Task<std::expected<void, TaskError>> (*)(NodeContext&);

class FlowGraph;
class FlowRun;

/**
 * @brief 构建期节点句柄: 声明端口与依赖.
 */
class FlowBuilder {
public:
    /** @brief 声明第 Slot 个数据输出端口(类型 T). */
    template <typename T>
    FlowBuilder& addOutput(size_t Slot);

    /** @brief 本节点第 Slot 个输入 ← 上游 Producer 的第 ProducerSlot 个输出. */
    template <typename T>
    FlowBuilder& addInput(size_t Slot, FlowBuilder& Producer, size_t ProducerSlot);

    /** @brief 外部输入(图外 Promise 经 Future 注入, 每轮执行前由调用方重设). */
    template <typename T>
    FlowBuilder& addExternalInput(size_t Slot, Future<T> Port);

    /** @brief 纯依赖边(信号端口, 上游完成即自动置位). */
    FlowBuilder& dependOn(FlowBuilder& Producer);

    FlowBuilder& priority(EPriority P);
    FlowBuilder& affinity(ENamedThread T);
    FlowBuilder& user(void* U);

private:
    friend class FlowGraph;
    FlowBuilder(uint32_t Index, FlowGraph* Owner) : NodeIndex(Index), Graph(Owner) {}
    uint32_t    NodeIndex = 0;
    FlowGraph*  Graph = nullptr;
};

/**
 * @brief 协程数据流图(构建后不可变, 跨帧共享).
 */
class FlowGraph {
public:
    explicit FlowGraph(std::string_view DebugName = {});
    ~FlowGraph();

    FlowGraph(FlowGraph const&)            = delete;
    FlowGraph& operator=(FlowGraph const&) = delete;

    /** @brief 添加节点(统一签名; 端口经返回的 FlowBuilder 声明). */
    [[nodiscard]] FlowBuilder& addNode(std::string_view Name, NodeFn Fn);

    /** @brief 构建: 校验类型一致/接线完备/无环, 平展存储. */
    [[nodiscard]] bool build();

    [[nodiscard]] bool isValid() const noexcept;
    [[nodiscard]] std::string_view getBuildError() const noexcept;
    [[nodiscard]] uint32_t getNodeCount() const noexcept;

private:
    friend class FlowBuilder;
    friend class FlowRun;

    void registerOutput(uint32_t Node, uint32_t Slot, size_t TypeStamp,
                        std::shared_ptr<task::FutureStateBase> (*Make)());
    void registerInput(uint32_t Consumer, uint32_t Slot,
                       uint32_t Producer, uint32_t ProducerSlot, size_t TypeStamp);
    void registerSignal(uint32_t Consumer, uint32_t Producer);
    void registerExternalInput(uint32_t Consumer, uint32_t Slot,
                               std::shared_ptr<task::FutureStateBase> State, size_t TypeStamp);

    struct Impl;
    std::unique_ptr<Impl> ImplPtr;
    std::shared_ptr<task::FlowStorage const> Storage;   // build() 后只读
};

/**
 * @brief 一次图执行的结果汇总.
 */
struct FlowRunResult {
    bool                    Succeeded        = true;
    uint32_t                ExecutedCount    = 0;   // 成功完成的节点数
    uint32_t                FailedCount      = 0;
    uint32_t                CancelledCount   = 0;
    uint32_t                TruncatedFailures = 0;
    double                  DurationMs       = 0.0;
    std::vector<TaskError>  Failures;               // 失败详情(上限 64 条)
};

/**
 * @brief 一次图执行(端口状态每轮原位重建; 可跨帧复用).
 * @note doRunSync 阻塞至全部节点终态且无在途任务后返回, 此后才可销毁.
 */
class FlowRun {
public:
    explicit FlowRun(FlowGraph const& Graph);
    ~FlowRun();

    FlowRun(FlowRun&& Other) noexcept;
    FlowRun& operator=(FlowRun&& Other) noexcept;
    FlowRun(FlowRun const&)            = delete;
    FlowRun& operator=(FlowRun const&) = delete;

    [[nodiscard]] bool isFinished() const noexcept;
    [[nodiscard]] uint32_t getCompletedCount() const noexcept;
    void requestStop() noexcept;

    /**
     * @brief 同步执行整张图(主线程等待语义: 泵 Main + 帮忙执行 + 即时唤醒).
     * @param Stop std::stop_token  外部取消.
     * @param Timeout std::optional<std::chrono::milliseconds>  可选超时(记录
     *        未终态节点名后取消全部未完成端口并排空; 永不返回的 Running
     *        节点仍会阻塞 —— 非抢占式模型).
     */
    [[nodiscard]] FlowRunResult doRunSync(
        WorkerPool& Pool,
        std::stop_token Stop = {},
        std::optional<std::chrono::milliseconds> Timeout = std::nullopt);

private:
    FlowGraph const*                  Graph = nullptr;
    std::shared_ptr<task::FlowRunCore> Core;
};

// ============================ 模板实现 ======================================

namespace task {

/** @brief 进程级类型戳(端口类型一致性校验). */
inline std::atomic<size_t> GNextTypeStamp{1};
template <typename T>
[[nodiscard]] inline size_t typeStamp() noexcept {
    static size_t const Stamp = GNextTypeStamp.fetch_add(1, std::memory_order_relaxed);
    return Stamp;
}

} // namespace task

template <typename T>
[[nodiscard]] NodePort<T> NodeContext::getInput(size_t Slot) const {
    auto const State = std::static_pointer_cast<task::FutureState<T>>(Run->Inputs[Slot]);
    return NodePort<T>{Future<T>(State), Run->JobData, &task::flowNodeThunk, Run->Priority, Run->Affinity};
}

[[nodiscard]] inline NodePort<void> NodeContext::getSignalInput(size_t Slot) const {
    auto const State = std::static_pointer_cast<task::FutureState<void>>(
        Run->Inputs[Run->DataInputCount + Slot]);
    return NodePort<void>{Future<void>(State), Run->JobData, &task::flowNodeThunk, Run->Priority, Run->Affinity};
}

template <typename T>
[[nodiscard]] Promise<T> NodeContext::getOutput(size_t Slot) const {
    return Promise<T>(std::static_pointer_cast<task::FutureState<T>>(Run->Outputs[Slot]));
}

template <typename T>
FlowBuilder& FlowBuilder::addOutput(size_t Slot) {
    Graph->registerOutput(NodeIndex, static_cast<uint32_t>(Slot),
                          task::typeStamp<T>(), &task::makeFutureStateErased<T>);
    return *this;
}

template <typename T>
FlowBuilder& FlowBuilder::addInput(size_t Slot, FlowBuilder& Producer, size_t ProducerSlot) {
    Graph->registerInput(NodeIndex, static_cast<uint32_t>(Slot),
                         Producer.NodeIndex, static_cast<uint32_t>(ProducerSlot), task::typeStamp<T>());
    return *this;
}

template <typename T>
FlowBuilder& FlowBuilder::addExternalInput(size_t Slot, Future<T> Port) {
    Graph->registerExternalInput(NodeIndex, static_cast<uint32_t>(Slot),
                                 std::static_pointer_cast<task::FutureStateBase>(Port.State),
                                 task::typeStamp<T>());
    return *this;
}

} // namespace infra
