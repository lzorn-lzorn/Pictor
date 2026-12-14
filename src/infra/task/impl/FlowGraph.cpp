//
// FlowGraph.cpp — 协程数据流依赖图内核实现
//

#include <infra/task/FlowGraph.hpp>

#include <infra/common/Basic.hpp>
#include <infra/common/Exception.hpp>

#include <cassert>
#include <queue>
#include <semaphore>
#include <thread>

namespace infra::task {

// ============================ Future 状态基类实现 ===========================

bool FutureStateBase::trySetError(TaskError NewError) {
    // P0-1 修复: 载荷先于终态发布(单生产者契约: 先写成员, 再 CAS 发布).
    Error = std::move(NewError);
    uint32_t Expected = 0;
    if (!Status.compare_exchange_strong(Expected, 2, std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
        return false;   // 竞争失败: 本错误作废, 由胜者发布
    }
    drain();
    return true;
}

bool FutureStateBase::trySetCancelled() {
    uint32_t Expected = 0;
    if (!Status.compare_exchange_strong(Expected, 3, std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
        return false;
    }
    drain();
    return true;
}

void FutureStateBase::resetForReuse() noexcept {
    Status.store(0, std::memory_order_relaxed);
    Continuations.store(nullptr, std::memory_order_relaxed);
    Error = {};
}

void FutureStateBase::drain() noexcept {
    FutureContinuation* Head = Continuations.exchange(nullptr, std::memory_order_acq_rel);
    while (Head != nullptr) {
        FutureContinuation* const Next = Head->Next;
        // P0-2: 弹栈即独占 —— 被弹出的每个节点恰好投递一次(无需认领标志):
        // 摘链仲裁保证"自恢复的节点绝不留在栈上、留在栈上的节点绝不双投递".
        Job const Item = makeContinuationJob(Head);
        bool Enqueued = false;
        if (Head->Affinity == ENamedThread::Any) {
            Enqueued = Sink.Submit != nullptr && Sink.Submit(Sink.Owner, Item, Head->Priority);
        } else {
            Enqueued = Sink.SubmitNamed != nullptr && Sink.SubmitNamed(Sink.Owner, Item, Head->Affinity);
        }
        if (!Enqueued) {
            Item.Invoke(Item.Data);   // 无 Sink / 被拒: 内联恢复(回退模式的既有契约)
        }
        Head = Next;
    }
}

// ============================ 图内核 =========================================

inline constexpr uint32_t FlowMaxRecordedFailures = 64;
inline constexpr uint32_t FlowRunSyncSpinBudget  = 64;
inline constexpr auto     FlowRunSyncSleepStep   = std::chrono::microseconds(100);

/** @brief 端口工厂(构建期注册的类型化创建函数). */
using FlowPortFactory = std::shared_ptr<FutureStateBase> (*)();

/** @brief 输入端口连线(构建期平展). */
struct FlowEdge {
    uint32_t Producer     = ~0u;   // 内部边: 生产者节点
    uint32_t ProducerSlot = 0;
    uint32_t ConsumerSlot = 0;
    bool     External     = false;
    std::shared_ptr<FutureStateBase> ExternalState;
    size_t   TypeStamp    = 0;
};

/** @brief 节点存储(构建后只读). */
struct FlowNodeDef {
    std::string   Name;
    NodeFn        Fn = nullptr;
    void*         User = nullptr;
    EPriority     Priority = EPriority::Normal;
    ENamedThread  Affinity = ENamedThread::Any;
    uint32_t      DataOutputCount   = 0;
    uint32_t      SignalOutputCount = 0;
    uint32_t      DataInputCount    = 0;
    std::vector<FlowPortFactory> OutputFactories;   // [数据槽..., 信号槽...]
    std::vector<size_t>          OutputTypeStamps;  // 仅数据槽
    std::vector<FlowEdge>        DataEdges;
    std::vector<FlowEdge>        SignalEdges;
};

/** @brief 图存储(GraphDef 角色; 纯不可变). */
struct FlowStorage {
    std::vector<FlowNodeDef> Nodes;
    std::string              BuildError;
};

/** @brief 每节点执行状态. */
struct FlowNodeRun {
    std::atomic<uint32_t> State{0};         // EFlowNodeState 底层值
    // P0-3 修复: 挂起窗口期间的恢复作业拦截标记 —— thunk 的 CAS 门卫在
    // 状态仍为 Running(协程正在挂起)时置位, 原 thunk 落位 Suspended 后据此
    // 补投递, 消除"登记等待与落位 Suspended 之间丢失唯一唤醒"的窗口.
    std::atomic<uint32_t> ResumePending{0};
};

/** @brief 节点入队载荷(只持核心 weak_ptr, 无强引用环). */
struct FlowJobData {
    std::weak_ptr<FlowRunCore> Core;
    uint32_t Index = 0;
};

struct FlowRunCore {
    std::shared_ptr<FlowStorage const> Storage;

    std::unique_ptr<FlowNodeRun[]>                              States;
    std::unique_ptr<FlowNodeRunData[]>                          NodeRuns;
    std::unique_ptr<NodeContext[]>                              Contexts;
    std::unique_ptr<Task<std::expected<void, TaskError>>[]>     NodeTasks;
    std::unique_ptr<FlowJobData[]>                              JobDatas;

    std::stop_source      StopSource;
    // P1 修复: 独立取消请求位 —— 等待循环据此触发端口级取消(requestStop
    // 不再只能经外部 stop_token 生效).
    std::atomic<bool>     StopRequested{false};
    std::atomic<uint32_t> CompletedCount{0};
    std::atomic<uint32_t> InFlight{0};
    std::counting_semaphore<1u << 30> Progress{0};
    std::vector<TaskError> Failures;
    mutable std::mutex     FailureMutex;
    uint32_t               TruncatedFailures = 0;
    uint64_t               RunStartNs        = 0;
    WorkerPool*            ActivePool        = nullptr;

    explicit FlowRunCore(std::shared_ptr<FlowStorage const> InStorage)
        : Storage(std::move(InStorage)) {
        size_t const Count = Storage->Nodes.size();
        States    = std::unique_ptr<FlowNodeRun[]>(new FlowNodeRun[Count]());
        NodeRuns  = std::unique_ptr<FlowNodeRunData[]>(new FlowNodeRunData[Count]());
        Contexts  = std::unique_ptr<NodeContext[]>(new NodeContext[Count]());
        NodeTasks = std::unique_ptr<Task<std::expected<void, TaskError>>[]>(
            new Task<std::expected<void, TaskError>>[Count]());
        JobDatas  = std::unique_ptr<FlowJobData[]>(new FlowJobData[Count]());
    }
};

[[nodiscard]] inline uint64_t nowNanoseconds() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

[[nodiscard]] constexpr uint32_t stateValue(EFlowNodeState const State) noexcept {
    return static_cast<uint32_t>(State);
}

void failNode(FlowRunCore& Core, uint32_t Index, TaskError Error);
void finishNode(FlowRunCore& Core, uint32_t Index);

/** @brief 图内端口扇出的调度 Sink: 入队前自增在途计数. */
bool graphSubmit(void* Owner, Job Item, EPriority Priority) noexcept {
    auto* const Core = static_cast<FlowRunCore*>(Owner);
    Core->InFlight.fetch_add(1, std::memory_order_relaxed);
    if (Core->ActivePool->submit(Item, Priority)) {
        return true;
    }
    Core->InFlight.fetch_sub(1, std::memory_order_relaxed);
    return false;
}

bool graphSubmitNamed(void* Owner, Job Item, ENamedThread Thread) noexcept {
    auto* const Core = static_cast<FlowRunCore*>(Owner);
    Core->InFlight.fetch_add(1, std::memory_order_relaxed);
    bool Accepted = false;
    if (Thread == ENamedThread::Main) {
        for (;;) {
            if (Core->ActivePool->tryPushNamed(Item, Thread)) { Accepted = true; break; }
            if (Core->ActivePool->isStopping()) break;
            if (isOnAnyWorkerThread()) {
                relax();   // worker 不代行 Main 亲和任务: 退避重试
            } else {
                Core->ActivePool->pumpNamed(ENamedThread::Main);   // 驱动线程就地排空
            }
        }
    } else {
        Accepted = Core->ActivePool->submitNamed(Item, Thread);
    }
    if (!Accepted) {
        Core->InFlight.fetch_sub(1, std::memory_order_relaxed);
    }
    return Accepted;
}

/** @brief 节点入队(按亲和分发; 被拒转 Failed, 绝不挂图). */
void graphEnqueue(FlowRunCore& Core, uint32_t Index) {
    FlowNodeDef const& Def = Core.Storage->Nodes[Index];
    Job Item{&Core.JobDatas[Index], &flowNodeThunk};
    bool Accepted = false;
    if (Def.Affinity == ENamedThread::Any) {
        Accepted = graphSubmit(&Core, Item, Def.Priority);
    } else {
        Accepted = graphSubmitNamed(&Core, Item, Def.Affinity);
    }
    if (!Accepted) {
        failNode(Core, Index, makeNodeFailedError("task queue rejected node (pool stopping)"));
    }
}

/**
 * @brief 节点失败: 记录 + 全部未完成输出端口置 Error 并扇出(下游逐级收敛).
 */
void failNode(FlowRunCore& Core, uint32_t const Index, TaskError Error) {
    Core.States[Index].State.store(task::stateValue(EFlowNodeState::Failed), std::memory_order_release);
    {
        std::lock_guard Lock(Core.FailureMutex);
        if (Core.Failures.size() < FlowMaxRecordedFailures) {
            Core.Failures.push_back(std::move(Error));
        } else {
            ++Core.TruncatedFailures;
        }
    }
    for (auto const& Out : Core.NodeRuns[Index].Outputs) {
        if (Out->Status.load(std::memory_order_acquire) == 0) {
            (void)Out->trySetError(makeNodeFailedError("upstream node failed"));
        }
    }
    Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
    Core.Progress.release();
}

/**
 * @brief 节点成功完成: 自动完成信号输出, 校验数据输出完备后计终态.
 */
void finishNode(FlowRunCore& Core, uint32_t const Index) {
    FlowNodeDef const& Def = Core.Storage->Nodes[Index];
    auto& Run = Core.NodeRuns[Index];

    for (uint32_t Slot = Def.DataOutputCount; Slot < Run.Outputs.size(); ++Slot) {
        auto const Signal = std::static_pointer_cast<task::FutureState<void>>(Run.Outputs[Slot]);
        (void)Signal->trySetDone();
    }
    TaskError Missing;
    for (uint32_t Slot = 0; Slot < Def.DataOutputCount; ++Slot) {
        if (Run.Outputs[Slot]->Status.load(std::memory_order_acquire) == 0) {
            Missing = makeNodeFailedError(
                "node '" + Def.Name + "' did not emit output #" + std::to_string(Slot));
            break;
        }
    }
    if (Missing) {
        failNode(Core, Index, std::move(Missing));
        return;
    }
    Core.States[Index].State.store(task::stateValue(EFlowNodeState::Done), std::memory_order_release);
    Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
    Core.Progress.release();
}

/** @brief 外部取消: 全部未完成端口置 Cancelled, 挂起节点经扇出唤醒收敛. */
void doCancelAll(FlowRunCore& Core) noexcept {
    size_t const Count = Core.Storage->Nodes.size();
    for (size_t Index = 0; Index < Count; ++Index) {
        FlowNodeRunData& Run = Core.NodeRuns[Index];
        for (auto const& State : Run.Outputs) {
            if (State->Status.load(std::memory_order_relaxed) == 0) {
                (void)State->trySetCancelled();
            }
        }
        for (auto const& State : Run.Inputs) {
            if (State->Status.load(std::memory_order_relaxed) == 0) {
                (void)State->trySetCancelled();
            }
        }
    }
}

/**
 * @brief 节点执行 thunk(池任务入口; 迟到/重复恢复经 CAS 门卫退出).
 * @note 节点协程推进至"await 未就绪端口"(挂起)或完成; 挂起时置 Suspended,
 *       恢复一律经本 thunk(端口扇出的续体载荷 = FlowJobData)带回状态机.
 */
void flowNodeThunk(void* Raw) noexcept {
    FlowJobData const& Data = *static_cast<FlowJobData const*>(Raw);
    std::shared_ptr<FlowRunCore> const Core = Data.Core.lock();
    if (!Core) {
        return;   // 迟到任务: 核心已随 FlowRun 销毁(防御路径, 不动已亡核心)
    }
    FlowNodeRun& Node = Core->States[Data.Index];

    uint32_t Expected = Node.State.load(std::memory_order_acquire);
    for (;;) {
        if (Expected == task::stateValue(EFlowNodeState::Idle) ||
            Expected == task::stateValue(EFlowNodeState::Suspended)) {
            if (Node.State.compare_exchange_weak(Expected, task::stateValue(EFlowNodeState::Running),
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_relaxed)) {
                break;
            }
            continue;
        }
        // 迟到/重复恢复: 只结算. 若节点正处于 Running(原 resume 尚在执行、
        // 可能即将挂起), 置拦截标记, 由原 thunk 落位 Suspended 后补投递
        // (P0-3: 消除"登记等待"与"落位 Suspended"之间的丢失唤醒窗口).
        if (Expected == task::stateValue(EFlowNodeState::Running)) {
            Node.ResumePending.store(1, std::memory_order_release);
        }
        Core->InFlight.fetch_sub(1, std::memory_order_acq_rel);
        return;
    }

    Task<std::expected<void, TaskError>>& NodeTask = Core->NodeTasks[Data.Index];
    NodeTask.getHandle().resume();

    if (NodeTask.isReady()) {
        std::expected<void, TaskError> Result;
#if HAS_EXCEPTIONS
        try {
            // P1 修复: 节点协程异常经 get 重抛 —— 转为图失败, 不在 noexcept
            // thunk 边界直接 terminate.
            Result = NodeTask.get();
        } catch (std::exception const& Exception) {
            Result = std::unexpected(makeNodeFailedError(Exception.what()));
        } catch (...) {
            Result = std::unexpected(makeNodeFailedError("node coroutine threw unknown exception"));
        }
#else
        Result = NodeTask.get();
#endif
        if (!Result) {
            failNode(*Core, Data.Index, Result.error());
        } else {
            finishNode(*Core, Data.Index);
        }
    } else {
        Node.State.store(task::stateValue(EFlowNodeState::Suspended), std::memory_order_release);
        // 挂起窗口期间有恢复作业被门卫拦截: 补投递一次(state 已为 Suspended,
        // 下一次 CAS 必然成功; 与端口自身的正常扇出经 CAS 门卫互斥, 无双恢复).
        if (Node.ResumePending.exchange(0, std::memory_order_acq_rel)) {
            graphEnqueue(*Core, Data.Index);
        }
    }
    Core->InFlight.fetch_sub(1, std::memory_order_acq_rel);
}

} // namespace infra::task

namespace infra {

struct FlowGraph::Impl {
    std::string DebugName;

    std::vector<std::unique_ptr<FlowBuilder>> Builders;
    std::vector<std::string>                  NodeNames;
    std::vector<NodeFn>                       Fns;
    std::vector<void*>                        Users;
    std::vector<EPriority>                    Priorities;
    std::vector<ENamedThread>                 Affinities;
    std::vector<std::vector<task::FlowPortFactory>> OutputFactories;
    std::vector<std::vector<size_t>>                OutputTypeStamps;
    std::vector<std::vector<task::FlowEdge>>        DataEdges;
    std::vector<std::vector<task::FlowEdge>>        SignalEdges;
    std::vector<uint32_t>                           SignalOutputCounts;

    bool        HasBuilt = false;
    std::string BuildError;
};

FlowGraph::FlowGraph(std::string_view const DebugName)
    : ImplPtr(new FlowGraph::Impl()) {   // 直接 new: 私有嵌套类的访问检查须在本类上下文
    ImplPtr->DebugName = DebugName;
}

FlowGraph::~FlowGraph() = default;

FlowBuilder& FlowGraph::addNode(std::string_view const Name, NodeFn const Fn) {
    FlowGraph::Impl& B = *ImplPtr;
    assert(!B.HasBuilt && Fn != nullptr && "FlowGraph::addNode: 构建后不可修改 / 函数须非空");
    uint32_t const Index = static_cast<uint32_t>(B.NodeNames.size());
    B.NodeNames.emplace_back(Name);
    B.Fns.push_back(Fn);
    B.Users.push_back(nullptr);
    B.Priorities.push_back(EPriority::Normal);
    B.Affinities.push_back(ENamedThread::Any);
    B.OutputFactories.emplace_back();
    B.OutputTypeStamps.emplace_back();
    B.DataEdges.emplace_back();
    B.SignalEdges.emplace_back();
    B.SignalOutputCounts.push_back(0);
    auto Builder = std::unique_ptr<FlowBuilder>(new FlowBuilder(Index, this));   // 私有构造: 直接 new
    FlowBuilder& Ref = *Builder;
    B.Builders.push_back(std::move(Builder));
    return Ref;
}

void FlowGraph::registerOutput(uint32_t const Node, uint32_t const Slot, size_t const TypeStamp,
                               task::FlowPortFactory Make) {
    assert(!ImplPtr->HasBuilt && Slot == ImplPtr->OutputFactories[Node].size() && "addOutput: 槽须顺序追加");
    ImplPtr->OutputFactories[Node].push_back(Make);
    ImplPtr->OutputTypeStamps[Node].push_back(TypeStamp);
}

void FlowGraph::registerInput(uint32_t const Consumer, uint32_t const Slot,
                              uint32_t const Producer, uint32_t const ProducerSlot,
                              size_t const TypeStamp) {
    assert(!ImplPtr->HasBuilt && Slot == ImplPtr->DataEdges[Consumer].size() && "addInput: 槽须顺序追加");
    task::FlowEdge Edge;
    Edge.Producer     = Producer;
    Edge.ProducerSlot = ProducerSlot;
    Edge.ConsumerSlot = Slot;
    Edge.TypeStamp    = TypeStamp;
    ImplPtr->DataEdges[Consumer].push_back(Edge);
}

void FlowGraph::registerSignal(uint32_t const Consumer, uint32_t const Producer) {
    assert(!ImplPtr->HasBuilt);
    // P1 修复: 信号边必须有对应的 FutureState<void> 工厂 —— 与数据槽分开
    // 编号、各自创建, 运行期按 void 类型取用(不再别名数据槽).
    uint32_t const ProducerSlot = ImplPtr->SignalOutputCounts[Producer]++;
    ImplPtr->OutputFactories[Producer].push_back(&task::makeFutureStateErased<void>);
    task::FlowEdge Edge;
    Edge.Producer     = Producer;
    Edge.ProducerSlot = ProducerSlot;
    Edge.ConsumerSlot = static_cast<uint32_t>(ImplPtr->SignalEdges[Consumer].size());
    ImplPtr->SignalEdges[Consumer].push_back(Edge);
}

void FlowGraph::registerExternalInput(uint32_t const Consumer, uint32_t const Slot,
                                      std::shared_ptr<task::FutureStateBase> State,
                                      size_t const TypeStamp) {
    assert(!ImplPtr->HasBuilt && Slot == ImplPtr->DataEdges[Consumer].size() && State != nullptr);
    task::FlowEdge Edge;
    Edge.External     = true;
    Edge.ExternalState = std::move(State);
    Edge.ConsumerSlot = Slot;
    Edge.TypeStamp    = TypeStamp;
    ImplPtr->DataEdges[Consumer].push_back(Edge);
}

bool FlowGraph::build() {
    FlowGraph::Impl& B = *ImplPtr;
    if (B.HasBuilt) {
        assert(false && "FlowGraph::build: 不可重复调用");
        B.BuildError = "builder already used";
        return false;
    }
    B.HasBuilt = true;

    size_t const NodeCount = B.NodeNames.size();

    // ① 校验内部边: 生产者槽位存在 / 数据槽类型戳一致
    for (uint32_t Consumer = 0; Consumer < NodeCount; ++Consumer) {
        for (auto const& Edge : B.DataEdges[Consumer]) {
            if (Edge.External) {
                continue;
            }
            if (Edge.Producer >= NodeCount ||
                Edge.ProducerSlot >= B.OutputFactories[Edge.Producer].size()) {
                B.BuildError = "node '" + B.NodeNames[Consumer] + "' references invalid upstream port";
                return false;
            }
            uint32_t const ProducerDataCount = static_cast<uint32_t>(B.OutputTypeStamps[Edge.Producer].size());
            if (Edge.ProducerSlot < ProducerDataCount &&
                Edge.TypeStamp != B.OutputTypeStamps[Edge.Producer][Edge.ProducerSlot]) {
                B.BuildError = "node '" + B.NodeNames[Consumer] + "' input type mismatch";
                return false;
            }
        }
        for (auto const& Edge : B.SignalEdges[Consumer]) {
            if (Edge.Producer >= NodeCount ||
                Edge.ProducerSlot >= B.OutputFactories[Edge.Producer].size()) {
                B.BuildError = "node '" + B.NodeNames[Consumer] + "' references invalid upstream signal";
                return false;
            }
        }
    }

    // ② 环检测(Kahn, 内部边)
    std::vector<uint32_t> Indegree(NodeCount, 0);
    for (uint32_t Consumer = 0; Consumer < NodeCount; ++Consumer) {
        for (auto const& Edge : B.DataEdges[Consumer]) {
            if (!Edge.External) ++Indegree[Consumer];
        }
        for (auto const& Edge : B.SignalEdges[Consumer]) {
            (void)Edge;
            ++Indegree[Consumer];
        }
    }
    std::queue<uint32_t> Queue;
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        if (Indegree[Index] == 0) Queue.push(Index);
    }
    uint32_t Visited = 0;
    while (!Queue.empty()) {
        uint32_t const Current = Queue.front();
        Queue.pop();
        ++Visited;
        auto const Decrement = [&](uint32_t const Next) {
            if (--Indegree[Next] == 0) Queue.push(Next);
        };
        for (uint32_t Next = 0; Next < NodeCount; ++Next) {
            for (auto const& Edge : B.DataEdges[Next]) {
                if (!Edge.External && Edge.Producer == Current) Decrement(Next);
            }
            for (auto const& Edge : B.SignalEdges[Next]) {
                if (Edge.Producer == Current) Decrement(Next);
            }
        }
    }
    if (Visited != NodeCount) {
        B.BuildError = "cycle detected";
        return false;
    }

    // ③ 平展存储
    auto NewStorage = std::make_shared<task::FlowStorage>();
    NewStorage->Nodes.reserve(NodeCount);
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        task::FlowNodeDef Def;
        Def.Name               = std::move(B.NodeNames[Index]);
        Def.Fn                 = B.Fns[Index];
        Def.User               = B.Users[Index];
        Def.Priority           = B.Priorities[Index];
        Def.Affinity           = B.Affinities[Index];
        Def.DataOutputCount    = static_cast<uint32_t>(B.OutputTypeStamps[Index].size());
        Def.SignalOutputCount  = B.SignalOutputCounts[Index];
        Def.DataInputCount     = static_cast<uint32_t>(B.DataEdges[Index].size());
        Def.OutputFactories    = std::move(B.OutputFactories[Index]);
        Def.OutputTypeStamps   = std::move(B.OutputTypeStamps[Index]);
        Def.DataEdges          = std::move(B.DataEdges[Index]);
        Def.SignalEdges        = std::move(B.SignalEdges[Index]);
        NewStorage->Nodes.push_back(std::move(Def));
    }
    Storage = std::move(NewStorage);
    return true;
}

bool FlowGraph::isValid() const noexcept {
    return Storage != nullptr && Storage->BuildError.empty();
}

std::string_view FlowGraph::getBuildError() const noexcept {
    // P1 修复: 构建失败时 Storage 尚未安装 —— 回退到 builder 侧诊断.
    if (ImplPtr && !ImplPtr->BuildError.empty()) {
        return ImplPtr->BuildError;
    }
    if (!Storage || Storage->BuildError.empty()) return {};
    return Storage->BuildError;
}

uint32_t FlowGraph::getNodeCount() const noexcept {
    return Storage ? static_cast<uint32_t>(Storage->Nodes.size()) : 0;
}

// ============================ FlowRun ========================================

FlowRun::FlowRun(FlowGraph const& Graph)
    : Graph(&Graph) {
    assert(Graph.isValid() && "FlowRun: 图定义必须有效");
    if (Graph.isValid()) {
        Core = std::make_shared<task::FlowRunCore>(Graph.Storage);
    }
}

FlowRun::~FlowRun() = default;

FlowRun::FlowRun(FlowRun&& Other) noexcept
    : Graph(std::exchange(Other.Graph, nullptr))
    , Core(std::move(Other.Core)) {
}

FlowRun& FlowRun::operator=(FlowRun&& Other) noexcept {
    if (this != &Other) {
        Graph = std::exchange(Other.Graph, nullptr);
        Core  = std::move(Other.Core);
    }
    return *this;
}

bool FlowRun::isFinished() const noexcept {
    return Graph != nullptr && Core != nullptr &&
           Core->CompletedCount.load(std::memory_order_acquire) == Graph->getNodeCount();
}

uint32_t FlowRun::getCompletedCount() const noexcept {
    return Core ? Core->CompletedCount.load(std::memory_order_acquire) : 0;
}

void FlowRun::requestStop() noexcept {
    if (Core) {
        Core->StopRequested.store(true, std::memory_order_release);
        Core->StopSource.request_stop();
    }
}

namespace {

/** @brief 重置单轮执行: 端口状态/节点任务/上下文/载荷原位重建. */
void doReset(std::shared_ptr<task::FlowRunCore> const& Core) {
    task::FlowStorage const& Storage = *Core->Storage;
    uint32_t const NodeCount = static_cast<uint32_t>(Storage.Nodes.size());

    Core->CompletedCount.store(0, std::memory_order_relaxed);
    Core->InFlight.store(0, std::memory_order_relaxed);
    Core->StopRequested.store(false, std::memory_order_relaxed);
    Core->Failures.clear();
    Core->TruncatedFailures = 0;
    Core->StopSource = std::stop_source{};

    task::SchedulerSink const Sink{&task::graphSubmit, &task::graphSubmitNamed, Core.get()};

    // P0-5 修复: 两阶段装配 —— 先为【全部】节点创建输出端口状态, 再统一
    // 接线输入(输入可能指向添加顺序更靠后的生产者, 单遍循环会索引空向量).
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        task::FlowNodeDef const& Def = Storage.Nodes[Index];
        task::FlowNodeRunData& Run = Core->NodeRuns[Index];
        Run.Outputs.clear();
        Run.Outputs.reserve(Def.OutputFactories.size());
        for (auto const& Make : Def.OutputFactories) {
            auto State = Make();
            State->Sink = Sink;
            Run.Outputs.push_back(std::move(State));
        }
    }
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        task::FlowNodeDef const& Def = Storage.Nodes[Index];
        task::FlowNodeRunData& Run = Core->NodeRuns[Index];

        // 输入端口装配(内部边指向生产者输出; 外部边不再复位调用方共享状态,
        // 仅为本轮执行改挂图内 Sink —— 在途计数与扇出都经图内核, 见 P0-3)
        Run.Inputs.clear();
        Run.Inputs.reserve(Def.DataEdges.size() + Def.SignalEdges.size());
        auto const Wire = [&](task::FlowEdge const& Edge) {
            if (Edge.External) {
                Edge.ExternalState->Sink = Sink;   // 归属本轮执行(单发契约: 外部状态每轮一次性使用)
                Run.Inputs.push_back(Edge.ExternalState);
            } else {
                Run.Inputs.push_back(Core->NodeRuns[Edge.Producer].Outputs[Edge.ProducerSlot]);
            }
        };
        for (auto const& Edge : Def.DataEdges) Wire(Edge);
        for (auto const& Edge : Def.SignalEdges) Wire(Edge);

        Run.DataInputCount = Def.DataInputCount;
        Run.JobData        = &Core->JobDatas[Index];
        Run.Priority       = Def.Priority;
        Run.Affinity       = Def.Affinity;

        // 状态/载荷/上下文
        Core->States[Index].State.store(task::stateValue(EFlowNodeState::Idle), std::memory_order_relaxed);
        Core->States[Index].ResumePending.store(0, std::memory_order_relaxed);
        Core->JobDatas[Index] = task::FlowJobData{
            .Core = std::weak_ptr<task::FlowRunCore>(Core),
            .Index = Index};
        Core->Contexts[Index] = NodeContext{Def.User, Core->StopSource.get_token(), &Run};

        // 节点协程急切创建(帧分配失败等创建期异常 → 节点失败)
        bool Created = false;
#if HAS_EXCEPTIONS
        try {
            Core->NodeTasks[Index] = Def.Fn(Core->Contexts[Index]);
            Created = true;
        } catch (std::exception const& Exception) {
            task::failNode(*Core, Index, makeNodeFailedError(Exception.what()));
        } catch (...) {
            task::failNode(*Core, Index, makeNodeFailedError("node creation threw unknown exception"));
        }
#else
        Core->NodeTasks[Index] = Def.Fn(Core->Contexts[Index]);
        Created = true;
#endif
        if (!Created) {
            Core->NodeTasks[Index] = Task<std::expected<void, TaskError>>{};
        }
    }
}

[[nodiscard]] FlowRunResult makeResult(task::FlowRunCore const& Core, uint32_t const NodeCount) {
    FlowRunResult Result;
    // P1 修复: 计数以节点状态为准(Failed/Cancelled 各自独立统计), 与
    // 诊断采样(Failures, 上限 64)分离.
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        uint32_t const Value = Core.States[Index].State.load(std::memory_order_relaxed);
        if (Value == task::stateValue(EFlowNodeState::Done)) {
            ++Result.ExecutedCount;
        } else if (Value == task::stateValue(EFlowNodeState::Failed)) {
            ++Result.FailedCount;
        } else if (Value == task::stateValue(EFlowNodeState::Cancelled)) {
            ++Result.CancelledCount;
        }
    }
    {
        std::lock_guard Lock(Core.FailureMutex);
        Result.Failures          = Core.Failures;
        Result.TruncatedFailures = Core.TruncatedFailures;
    }
    Result.Succeeded = Result.FailedCount == 0 && Result.ExecutedCount == NodeCount &&
                       Core.CompletedCount.load(std::memory_order_acquire) == NodeCount;
    return Result;
}

} // namespace

FlowRunResult FlowRun::doRunSync(
    WorkerPool& Pool,
    std::stop_token Stop,
    std::optional<std::chrono::milliseconds> Timeout) {
    FlowRunResult Result;
    if (Graph == nullptr || Core == nullptr) {
        Result.Succeeded = false;
        Result.Failures.push_back(makeGraphBuildError("run on invalid graph"));
        return Result;
    }

    auto const RunCore = Core;   // 执行期保活(载荷仅持 weak_ptr)
    RunCore->ActivePool = &Pool;
    doReset(RunCore);
    RunCore->RunStartNs = task::nowNanoseconds();

    uint32_t const NodeCount = Graph->getNodeCount();
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        task::graphEnqueue(*RunCore, Index);
    }

    std::chrono::steady_clock::time_point const Deadline =
        Timeout.has_value() ? std::chrono::steady_clock::now() + *Timeout
                            : std::chrono::steady_clock::time_point::max();
    bool TimeoutFired = false;
    uint32_t SpinBudget = task::FlowRunSyncSpinBudget;

    while (!isFinished() || RunCore->InFlight.load(std::memory_order_acquire) != 0) {
        if (Stop.stop_requested() ||
            RunCore->StopRequested.load(std::memory_order_acquire) ||
            (Timeout.has_value() && std::chrono::steady_clock::now() >= Deadline)) {
            if (Timeout.has_value() && !Stop.stop_requested() &&
                !RunCore->StopRequested.load(std::memory_order_acquire) &&
                !TimeoutFired && std::chrono::steady_clock::now() >= Deadline) {
                TimeoutFired = true;
                std::string Stuck;
                for (uint32_t Index = 0; Index < NodeCount && Stuck.size() < 256; ++Index) {
                    uint32_t const Value = RunCore->States[Index].State.load(std::memory_order_relaxed);
                    if (Value != task::stateValue(EFlowNodeState::Done) &&
                        Value != task::stateValue(EFlowNodeState::Failed)) {
                        if (!Stuck.empty()) Stuck += ", ";
                        Stuck += "'";
                        Stuck += RunCore->Storage->Nodes[Index].Name;
                        Stuck += "'";
                    }
                }
                {
                    std::lock_guard Lock(RunCore->FailureMutex);
                    if (RunCore->Failures.size() < task::FlowMaxRecordedFailures) {
                        RunCore->Failures.push_back(
                            makeTimeoutError("doRunSync timeout; non-terminal nodes: " + Stuck));
                    } else {
                        ++RunCore->TruncatedFailures;
                    }
                }
            }
            requestStop();
            task::doCancelAll(*RunCore);   // 幂等: 只取消仍 Pending 的端口
        }
        Pool.pumpNamed(ENamedThread::Main);
        if (Pool.tryExecuteOne()) {
            SpinBudget = task::FlowRunSyncSpinBudget;
            continue;
        }
        if (isFinished() && RunCore->InFlight.load(std::memory_order_acquire) == 0) {
            break;
        }
        if (SpinBudget != 0) {
            --SpinBudget;
            relax();
            continue;
        }
        (void)RunCore->Progress.try_acquire_for(task::FlowRunSyncSleepStep);
        SpinBudget = task::FlowRunSyncSpinBudget;
    }

    RunCore->ActivePool = nullptr;
    Result = makeResult(*RunCore, NodeCount);
    Result.DurationMs = static_cast<double>(task::nowNanoseconds() - RunCore->RunStartNs) / 1000000.0;
    return Result;
}

// ============================ FlowBuilder ====================================

FlowBuilder& FlowBuilder::dependOn(FlowBuilder& Producer) {
    Graph->registerSignal(NodeIndex, Producer.NodeIndex);
    return *this;
}

FlowBuilder& FlowBuilder::priority(EPriority const P) {
    Graph->ImplPtr->Priorities[NodeIndex] = P;
    return *this;
}

FlowBuilder& FlowBuilder::affinity(ENamedThread const T) {
    Graph->ImplPtr->Affinities[NodeIndex] = T;
    return *this;
}

FlowBuilder& FlowBuilder::user(void* const U) {
    Graph->ImplPtr->Users[NodeIndex] = U;
    return *this;
}

} // namespace infra
