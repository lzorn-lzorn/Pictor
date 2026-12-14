//
// TaskGraph.cpp — 任务依赖图内核实现
//

#include <infra/task/TaskGraph.hpp>

#include <infra/common/Basic.hpp>

#include <chrono>
#include <cstring>
#include <queue>
#include <semaphore>
#include <thread>
#include <unordered_map>

namespace infra::task {

// 每节点执行状态(持久分配, 每次执行原位重置) —— 从公开头下沉到内部实现.
struct NodeRun {
    std::atomic<int32_t>  Pending{0};     // 剩余未完成前置
    std::atomic<uint32_t> State{0};       // ENodeState 底层值
    // 动态依赖字: 高 32 位 = RunId(执行代际), 低 32 位 = 动态依赖计数.
    // 合并进单一原子字, 使"代际比对 + 计数增减"成为一次 CAS —— 消除迟到的
    // ExtraDependency::release 与下一轮 doReset 复用状态之间的 check-then-act
    // 窗口(否则晚归还仍会污染新一轮计数, 导致图挂起或依赖提前满足).
    std::atomic<uint64_t> ExtraDeps{0};
    std::atomic<uint32_t> Propagated{0};  // 成功传播认领标记(恰好一次)
};

// 图存储(节点/边/名字的持有者; GraphDef 为视图) —— 从公开头下沉到内部实现.
struct GraphStorage {
    uint32_t Generation = 0;
    std::vector<NodeDef>  Nodes;
    std::vector<NodeId>   Edges;        // 扁平后继边表
    std::vector<uint32_t> EdgeOffsets;  // 每个节点的后继区间 [i, i+1)
    std::vector<uint32_t> Indegrees;
    std::vector<NodeId>   StableTopo;   // 稳定拓扑序(名字字典序定序)
    std::vector<char>     NameArena;    // 节点名字驻留区(指针稳定)
    std::string BuildError;             // 构建失败原因(成功时为空)
};

namespace {

/**
 * @brief 图代际计数器(进程级, 单调递增). G- 前缀: 全局对象.
 */
inline std::atomic<uint32_t> GNextGraphGeneration{1};

/**
 * @brief 失败详情记录上限.
 */
inline constexpr uint32_t MaxRecordedFailures = 64;

/**
 * @brief 主循环空闲时的自旋预算与睡眠间隔.
 */
inline constexpr uint32_t RunSyncSpinBudget = 64;
inline constexpr auto     RunSyncSleepStep  = std::chrono::microseconds(100);

/**
 * @brief 当前时间(纳秒).
 */
[[nodiscard]] uint64_t nowNanoseconds() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

/**
 * @brief 把 ENodeState 转底层 uint32_t.
 */
[[nodiscard]] constexpr uint32_t stateValue(ENodeState const State) noexcept {
    return static_cast<uint32_t>(State);
}

/**
 * @brief 动态依赖原子字打包/解包: 高 32 位 RunId、低 32 位计数.
 * @note 合并进单一 atomic<uint64_t> 使"代际比对 + 计数增减"成为一次 CAS,
 *       消除 ExtraDependency::release 与下一轮 doReset 之间的 TOCTOU 窗口.
 */
[[nodiscard]] constexpr uint64_t packExtraDeps(uint32_t const RunId, uint32_t const Count) noexcept {
    return (static_cast<uint64_t>(RunId) << 32) | static_cast<uint64_t>(Count);
}
[[nodiscard]] constexpr uint32_t getExtraDepsRunId(uint64_t const Word) noexcept {
    return static_cast<uint32_t>(Word >> 32);
}
[[nodiscard]] constexpr uint32_t getExtraDepsCount(uint64_t const Word) noexcept {
    return static_cast<uint32_t>(Word);
}

} // namespace


/**
 * @brief 单次执行中每节点的入队负载(每次执行原位重置).
 * @note 只持有执行核心的 weak_ptr(不构成强引用环): thunk 入口先 lock,
 *       失败即退出(防御迟到任务); 执行期间核心由 GraphRun 的 RunCore
 *       强引用保活, 在途任务由 InFlightJobs 计数协议保证在 doRunSync
 *       返回前全部退出 —— 图存储随外部 GraphRun 释放, 不再泄漏.
 */
struct NodeJobData {
    std::weak_ptr<GraphRunCore> Core;
    NodeId Node;
};

/**
 * @brief NodeRun[] 的释放器(携带元素个数, 经引擎分配器归还).
 */
struct NodeRunArrayDeleter {
    size_t Count = 0;

    void operator()(NodeRun* Ptr) const noexcept {
        AllocatorFacade::deallocate(Ptr, Count * sizeof(NodeRun), alignof(NodeRun), TaskResourceId);
    }
};

/**
 * @brief 执行核心: 单次执行的全部可变状态.
 * @note 由 GraphRun(执行期间)与在途任务载荷(weak_ptr, 不形成强引用环)
 *       共享: 载荷只持 weak_ptr, 执行期保活由 GraphRun::RunCore 承担;
 *       doRunSync 以"全部节点终态 && 在途任务归零"为返回条件, 返回后
 *       不再存在任何指向 JobDatas 的迟到任务, 核心可安全随 GraphRun 销毁.
 * @note 执行状态(NodeStates)属于本核心而非 GraphStorage: 同一 GraphDef
 *       的多个 GraphRun 并发执行互不干扰.
 */
struct GraphRunCore {
    std::shared_ptr<GraphStorage const> Storage;

    // 执行状态: 每次执行原位重置; 经引擎分配器零初始化分配(跨线程可写).
    std::unique_ptr<NodeRun[], NodeRunArrayDeleter> States;
    std::unique_ptr<NodeJobData[]>                  JobDatas; // 全局 new 已被引擎分配器覆盖

    std::stop_source      StopSource;
    std::atomic<uint32_t> CompletedCount{0};
    // 在途任务计数: enqueueCore 入队前自增, invokeNodeThunk 退出时自减.
    // doRunSync 的返回条件 = 全部节点终态 && 本计数归零 —— 保证返回后
    // 队列中不再有指向 JobDatas 的迟到任务(载荷可随核心安全销毁).
    std::atomic<uint32_t> InFlightJobs{0};
    // 终态计数即唤醒(acq_rel + release): doRunSync 空闲等待被即时唤醒,
    // 不再依赖最长 100µs 的轮询.
    std::counting_semaphore<1u << 30> Progress{0};
    std::vector<TaskError>            Failures;
    mutable std::mutex                FailureMutex; // mutable: makeResult 在 const 路径持锁拷贝
    uint32_t                          TruncatedFailures = 0;
    uint64_t                          RunStartNs        = 0;
    std::atomic<uint32_t>             CurrentRunId{0}; // 执行代际(动态依赖的迟到归还校验)
    WorkerPool*                       ActivePool = nullptr;

    explicit GraphRunCore(std::shared_ptr<GraphStorage const> InStorage)
        : Storage(std::move(InStorage))
          // 注意: 后续初始化一律经成员 Storage 读取 —— 参数 InStorage 已被移空.
        , States(
              static_cast<NodeRun*>(AllocatorFacade::allocate(
                  Storage->Nodes.size() * sizeof(NodeRun), alignof(NodeRun),
                  TaskResourceId, /*IsZeroMemory*/ true, /*IsNoThrow*/ false)),
              NodeRunArrayDeleter{Storage->Nodes.size()})
        , JobDatas(std::unique_ptr<NodeJobData[]>(new NodeJobData[Storage->Nodes.size()]())) {
    }
};


// ============================ 核心静态助手 ==================================

namespace {

/**
 * @brief 节点执行 thunk(池任务入口; 迟到任务仅做 CAS 检查即退出).
 */
void invokeNodeThunk(void* Raw) noexcept;

/**
 * @brief 从失败节点出发 BFS 取消可达后继(定义在 failNodeCore 之后, 前置声明).
 */
void cancelUnreachableCore(task::GraphRunCore& Core, NodeId FailedNode);

/**
 * @brief 节点失败: 记录 + 取消可达后继(定义在 failNodeCore 之后, 前置声明).
 */
void failNodeCore(task::GraphRunCore& Core, NodeId Node, TaskError Error);

/**
 * @brief 按亲和分发入队一个已 Queued 的节点.
 * @note 入队被拒绝(池停止 / 队列无驱动者等)时把节点转为 Failed 并触发
 *       可达取消 —— 绝不把节点永久卡死在 Queued 使整图挂起.
 * @note Main 亲和采用【非阻塞入队 + 排空重试】: 驱动线程(非 worker)入队
 *       失败时就地 pumpNamed(Main) 排空一次再重试 —— 主线程既是提交者
 *       也是消费者, doRunSync 的超时检查始终可达, 大量 Main 根节点不再
 *       因阻塞式提交死锁; worker 线程不代行 Main 亲和任务(渲染等主线程
 *       独占资源), 仅退避重试(驱动线程持续泵队, 队列必然前进).
 * @note 入队前先自增 InFlightJobs, 入队被拒时回退 —— 与 thunk 退出的
 *       自减配合构成"在途任务"协议(见 GraphRunCore::InFlightJobs).
 */
void enqueueCore(task::GraphRunCore& Core, NodeId const Node) {
    NodeDef const& Def = Core.Storage->Nodes[Node.Index];
    Job Item{&Core.JobDatas[Node.Index], &invokeNodeThunk};
    // 先计在途再入队: 保证 thunk 的自减不可能先于本自增(队列推入在自增之后).
    Core.InFlightJobs.fetch_add(1, std::memory_order_relaxed);
    bool Accepted = false;
    if (Def.Affinity == ENamedThread::Any) {
        Accepted = Core.ActivePool->submit(Item, Def.Priority);
    } else if (Def.Affinity == ENamedThread::Main) {
        for (;;) {
            if (Core.ActivePool->tryPushNamed(Item, ENamedThread::Main)) {
                Accepted = true;
                break;
            }
            if (Core.ActivePool->isStopping()) {
                break;
            }
            if (isOnAnyWorkerThread()) {
                // worker 线程: 不代行 Main 亲和任务, 退避重试 —— doRunSync
                // 驱动线程在等待循环中持续泵队, 队列必然前进(无死锁).
                relax();
            } else {
                // 驱动线程自身: 就地排空一次再重试. 递归深度受"每次重试前
                // 队列被重新填满"事件次数约束(总入队数有限), 实际极浅.
                Core.ActivePool->pumpNamed(ENamedThread::Main);
            }
        }
    } else {
        Accepted = Core.ActivePool->submitNamed(Item, Def.Affinity);
    }
    if (!Accepted) {
        Core.InFlightJobs.fetch_sub(1, std::memory_order_relaxed);
        failNodeCore(Core, Node, makeNodeFailedError(
            "task queue rejected node (pool stopping or no driver for its affinity)"));
    }
}

/**
 * @brief 成功后继传播: 最后一个前置完成者触发入队.
 */
void propagateSuccessCore(task::GraphRunCore& Core, uint32_t const NodeIndex) {
    task::GraphStorage const& Storage = *Core.Storage;
    uint32_t const Begin = Storage.EdgeOffsets[NodeIndex];
    uint32_t const End   = Storage.EdgeOffsets[NodeIndex + 1];
    for (uint32_t Edge = Begin; Edge < End; ++Edge) {
        NodeId const Successor = Storage.Edges[Edge];
        NodeRun& State = Core.States[Successor.Index];
        if (State.Pending.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            continue;
        }
        uint32_t Expected = stateValue(ENodeState::Idle);
        if (State.State.compare_exchange_strong(
                Expected, stateValue(ENodeState::Queued), std::memory_order_acq_rel)) {
            enqueueCore(Core, Successor);
        }
    }
}

/**
 * @brief 节点失败: 记录 + 取消可达后继; 终态计数为最后一次访问.
 */
void failNodeCore(task::GraphRunCore& Core, NodeId const Node, TaskError Error) {
    NodeRun& State = Core.States[Node.Index];
    State.State.store(stateValue(ENodeState::Failed), std::memory_order_release);
    {
        std::lock_guard Lock(Core.FailureMutex);
        if (Core.Failures.size() < MaxRecordedFailures) {
            Core.Failures.push_back(std::move(Error));
        } else {
            ++Core.TruncatedFailures;   // 截断计数, 不静默丢失信息
        }
    }
    cancelUnreachableCore(Core, Node);
    Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
    Core.Progress.release();
}

/**
 * @brief 从失败节点出发 BFS 取消可达后继(Queued/Idle); Running 非抢占.
 */
void cancelUnreachableCore(task::GraphRunCore& Core, NodeId const FailedNode) {
    std::vector<uint32_t> Queue;
    Queue.push_back(FailedNode.Index);

    for (size_t Cursor = 0; Cursor < Queue.size(); ++Cursor) {
        uint32_t const Current = Queue[Cursor];
        task::GraphStorage const& Storage = *Core.Storage;
        uint32_t const Begin = Storage.EdgeOffsets[Current];
        uint32_t const End   = Storage.EdgeOffsets[Current + 1];
        for (uint32_t Edge = Begin; Edge < End; ++Edge) {
            NodeId const Successor = Storage.Edges[Edge];
            NodeRun& State = Core.States[Successor.Index];
            uint32_t Value = State.State.load(std::memory_order_relaxed);
            for (;;) {
                if (Value == stateValue(ENodeState::Idle) || Value == stateValue(ENodeState::Queued)) {
                    if (State.State.compare_exchange_weak(
                            Value, stateValue(ENodeState::Cancelled),
                            std::memory_order_acq_rel, std::memory_order_relaxed)) {
                        Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
                        Core.Progress.release();
                        Queue.push_back(Successor.Index);
                        break;
                    }
                } else {
                    // Running: 自然完成后其传播对已取消后继无效;
                    // Done/Failed/Cancelled: 已终态.
                    break;
                }
            }
        }
    }
}

/**
 * @brief 节点成功完成: 置 Done, 动态依赖未归零则等待补触发, 否则传播;
 *        终态计数为对运行状态的最后一次访问.
 */
void finishNodeCore(task::GraphRunCore& Core, NodeId const Node) {
    NodeRun& State = Core.States[Node.Index];
    State.State.store(stateValue(ENodeState::Done), std::memory_order_release);

    // 动态依赖未归零: 等待 ExtraDependency::release 补触发传播
    if (getExtraDepsCount(State.ExtraDeps.load(std::memory_order_acquire)) != 0) {
        Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
        Core.Progress.release();
        return;
    }
    if (State.Propagated.exchange(1, std::memory_order_acq_rel) == 0) {
        propagateSuccessCore(Core, Node.Index);
    }
    Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
    Core.Progress.release();
}

/**
 * @brief 节点执行 thunk(池任务入口).
 * @note 载荷只持核心 weak_ptr(无强引用环): lock 失败(核心已销毁, 防御
 *       路径)直接退出; lock 成功后先 CAS Queued→Running, 失败即退出,
 *       绝不进一步解引用执行状态. 在途计数 InFlightJobs 在本入口所有
 *       退出路径结算, 供 doRunSync 判定"迟到任务已全部排空".
 */
void invokeNodeThunk(void* Raw) noexcept {
    task::NodeJobData const& Data = *static_cast<task::NodeJobData const*>(Raw);
    std::shared_ptr<task::GraphRunCore> const Core = Data.Core.lock();
    if (!Core) {
        return;   // 迟到任务: 核心已随 GraphRun 销毁(防御路径), 无动作
    }
    NodeRun& State = Core->States[Data.Node.Index];

    uint32_t Expected = stateValue(ENodeState::Queued);
    if (!State.State.compare_exchange_strong(
            Expected, stateValue(ENodeState::Running), std::memory_order_acq_rel)) {
        Core->InFlightJobs.fetch_sub(1, std::memory_order_acq_rel);   // 迟到任务退出结算
        return;
    }

    // 不变量: 执行中的节点其全部前置必须为 Done
    assert(State.Pending.load(std::memory_order_acquire) == 0 &&
           "invariant violation: running node still has pending predecessors");

    // 观测: 执行线程的追踪环记录本节点的 Begin/End(带节点与执行 id)
    uint32_t const RunId = Core->CurrentRunId.load(std::memory_order_relaxed);
    TraceEvent Event;
    Event.Kind = ETraceEventKind::Begin;
    Event.NodeIndex = Data.Node.Index;
    Event.RunId = static_cast<uint16_t>(RunId);
    Event.TimestampNs = nowNanoseconds();
    Core->ActivePool->getThreadLocalTrace().push(Event);

    JobContext Context{Core, Data.Node};
    std::expected<void, TaskError> Result;
#if HAS_EXCEPTIONS
    try {
        Result = Core->Storage->Nodes[Data.Node.Index].Fn(Context);
    } catch (std::exception const& Exception) {
        Result = std::unexpected(makeNodeFailedError(Exception.what()));
    } catch (...) {
        Result = std::unexpected(makeNodeFailedError("node threw unknown exception"));
    }
#else
    Result = Core->Storage->Nodes[Data.Node.Index].Fn(Context);
#endif

    Event.Kind = ETraceEventKind::End;
    Event.TimestampNs = nowNanoseconds();
    Core->ActivePool->getThreadLocalTrace().push(Event);

    if (!Result) {
        failNodeCore(*Core, Data.Node, Result.error());
    } else {
        finishNodeCore(*Core, Data.Node);
    }
    Core->InFlightJobs.fetch_sub(1, std::memory_order_acq_rel);
}

} // namespace

} // namespace infra::task

namespace infra {
// 内部类型与文件级助手经 using 引入: 公开方法仍以无前缀名引用内部实现.
using infra::task::GraphRunCore;
using infra::task::GraphStorage;
using infra::task::NodeRun;
using infra::task::NodeJobData;
using infra::task::GNextGraphGeneration;
using infra::task::MaxRecordedFailures;
using infra::task::RunSyncSpinBudget;
using infra::task::RunSyncSleepStep;
using infra::task::nowNanoseconds;
using infra::task::stateValue;
using infra::task::packExtraDeps;
using infra::task::getExtraDepsRunId;
using infra::task::getExtraDepsCount;
using infra::task::enqueueCore;
using infra::task::propagateSuccessCore;

// ============================ GraphBuilder ==================================

struct GraphBuilder::Impl {
    explicit Impl(std::string_view InDebugName)
        : DebugName(InDebugName)
        , Generation(GNextGraphGeneration.fetch_add(1, std::memory_order_relaxed)) {
    }

    std::string DebugName;
    uint32_t    Generation;

    std::vector<std::string>              NodeNames;       // build() 前暂存, 落位后清空
    std::vector<NodeDef>                  Nodes;
    std::vector<std::vector<uint32_t>>    SuccessorLists;  // 邻接表(构建期)

    bool        HasBuilt   = false;
    std::string BuildError;
};

GraphBuilder::GraphBuilder(std::string_view const DebugName)
    : Impl_(std::make_unique<Impl>(DebugName)) {
}

GraphBuilder::~GraphBuilder() = default;

NodeId GraphBuilder::addNode(std::string_view const Name, NodeJobFn const Fn, GraphNodeOptions Options) {
    Impl& Impl = *Impl_;
    assert(!Impl.HasBuilt && "GraphBuilder 为单次使用: build() 后不可再修改");
    if (Impl.HasBuilt) {
        return NodeId{};
    }

    uint32_t const Index = static_cast<uint32_t>(Impl.Nodes.size());
    Impl.NodeNames.emplace_back(Name);

    NodeDef Def;
    Def.Name     = nullptr;   // build() 时驻留到名字域
    Def.Fn       = Fn;
    Def.User     = Options.User;
    Def.Priority = Options.Priority;
    Def.Affinity = Options.Affinity;
    Impl.Nodes.push_back(Def);
    Impl.SuccessorLists.emplace_back();

    return NodeId{Index, Impl.Generation};
}

void GraphBuilder::addDependency(NodeId const From, NodeId const To) {
    Impl& Impl = *Impl_;
    assert(!Impl.HasBuilt && "GraphBuilder 为单次使用: build() 后不可再修改");
    assert(From.Generation == Impl.Generation && To.Generation == Impl.Generation &&
           "addDependency: 句柄不属于本构建器");
    assert(From.Index < Impl.Nodes.size() && To.Index < Impl.Nodes.size() &&
           "addDependency: 句柄下标越界");
    if (Impl.HasBuilt || From.Generation != Impl.Generation || To.Generation != Impl.Generation ||
        From.Index >= Impl.Nodes.size() || To.Index >= Impl.Nodes.size()) {
        return;
    }
    Impl.SuccessorLists[From.Index].push_back(To.Index);
}

GraphDef GraphBuilder::build() {
    Impl& Impl = *Impl_;

    // 构建失败时也携带存储(仅 BuildError): 调用方可从返回的 GraphDef 读取原因
    auto const Fail = [](std::string Message) -> GraphDef {
        auto Storage = std::make_shared<task::GraphStorage>();
        Storage->BuildError = std::move(Message);
        GraphDef Result;
        Result.InnerStorage = std::move(Storage);
        return Result;
    };

    if (Impl.HasBuilt) {
        assert(false && "GraphBuilder 为单次使用: build() 不可重复调用");
        return Fail("builder already used");
    }
    Impl.HasBuilt = true;

    size_t const NodeCount = Impl.Nodes.size();

    // ① 校验: 执行函数非空
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        if (Impl.Nodes[Index].Fn == nullptr) {
            return Fail("node '" + Impl.NodeNames[Index] + "' has null function");
        }
    }

    // ② 校验: 名字唯一
    {
        std::unordered_map<std::string_view, uint32_t> NameToIndex;
        NameToIndex.reserve(NodeCount);
        for (uint32_t Index = 0; Index < NodeCount; ++Index) {
            if (!NameToIndex.emplace(Impl.NodeNames[Index], Index).second) {
                return Fail("duplicate node name '" + Impl.NodeNames[Index] + "'");
            }
        }
    }

    // ③ 入度统计
    std::vector<uint32_t> Indegrees(NodeCount, 0);
    for (std::vector<uint32_t> const& List : Impl.SuccessorLists) {
        for (uint32_t const Successor : List) {
            ++Indegrees[Successor];
        }
    }
    std::vector<uint32_t> const OriginalIndegrees = Indegrees;

    // ④ Kahn 稳定拓扑序(名字字典序定序, 结果可复现) + 拓扑层
    struct NameIndex {
        std::string_view Name;
        uint32_t         Index;
    };
    auto const NameGreater = [](NameIndex const& Left, NameIndex const& Right) {
        return Left.Name > Right.Name;
    };
    std::priority_queue<NameIndex, std::vector<NameIndex>, decltype(NameGreater)> Queue(NameGreater);

    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        if (Indegrees[Index] == 0) {
            Queue.push(NameIndex{Impl.NodeNames[Index], Index});
        }
    }

    std::vector<NodeId>   StableTopo;
    std::vector<uint32_t> TopoDepths(NodeCount, 0);
    StableTopo.reserve(NodeCount);
    while (!Queue.empty()) {
        NameIndex const Item = Queue.top();
        Queue.pop();
        StableTopo.push_back(NodeId{Item.Index, Impl.Generation});
        for (uint32_t const Successor : Impl.SuccessorLists[Item.Index]) {
            TopoDepths[Successor] = std::max(TopoDepths[Successor], TopoDepths[Item.Index] + 1);
            if (--Indegrees[Successor] == 0) {
                Queue.push(NameIndex{Impl.NodeNames[Successor], Successor});
            }
        }
    }

    if (StableTopo.size() != NodeCount) {
        // ⑤ 环检测失败: 汇总环内节点名
        std::string Names;
        for (uint32_t Index = 0; Index < NodeCount; ++Index) {
            if (Indegrees[Index] == 0) {
                continue;
            }
            if (!Names.empty()) {
                Names += ", ";
            }
            Names += "'" + Impl.NodeNames[Index] + "'";
        }
        return Fail("cycle detected involving nodes: " + Names);
    }

    // ⑥ 扁平后继边表
    std::vector<NodeId>   Edges;
    std::vector<uint32_t> EdgeOffsets;
    {
        size_t TotalEdges = 0;
        for (std::vector<uint32_t> const& List : Impl.SuccessorLists) {
            TotalEdges += List.size();
        }
        Edges.reserve(TotalEdges);
        EdgeOffsets.reserve(NodeCount + 1);
        EdgeOffsets.push_back(0);
        for (uint32_t Index = 0; Index < NodeCount; ++Index) {
            for (uint32_t const Successor : Impl.SuccessorLists[Index]) {
                Edges.push_back(NodeId{Successor, Impl.Generation});
            }
            EdgeOffsets.push_back(static_cast<uint32_t>(Edges.size()));
        }
    }

    // ⑦ 构建存储: 名字驻留 + 状态数组(持久分配, 每次执行原位重置)
    auto Storage = std::make_shared<task::GraphStorage>();
    Storage->Generation = Impl.Generation;

    size_t NameBytes = 0;
    for (std::string const& Name : Impl.NodeNames) {
        NameBytes += Name.size() + 1;
    }
    Storage->NameArena.resize(NameBytes);
    Storage->Nodes.resize(NodeCount);

    char* Cursor = Storage->NameArena.data();
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        NodeDef Def = Impl.Nodes[Index];
        std::memcpy(Cursor, Impl.NodeNames[Index].data(), Impl.NodeNames[Index].size() + 1);
        Def.Name      = Cursor;
        Def.TopoDepth = TopoDepths[Index];
        Cursor += Impl.NodeNames[Index].size() + 1;
        Storage->Nodes[Index] = Def;
    }

    Storage->Edges       = std::move(Edges);
    Storage->EdgeOffsets = std::move(EdgeOffsets);
    Storage->Indegrees   = std::move(OriginalIndegrees);
    Storage->StableTopo  = std::move(StableTopo);

    GraphDef Result;
    Result.InnerStorage = std::move(Storage);
    return Result;
}

// ============================ GraphDef ======================================

bool GraphDef::isValid() const noexcept {
    return InnerStorage != nullptr && InnerStorage->BuildError.empty();
}

std::string_view GraphDef::getBuildError() const noexcept {
    if (!InnerStorage || InnerStorage->BuildError.empty()) {
        return {};
    }
    return InnerStorage->BuildError;
}

uint32_t GraphDef::getNodeCount() const noexcept {
    return InnerStorage ? static_cast<uint32_t>(InnerStorage->Nodes.size()) : 0;
}

uint32_t GraphDef::getGeneration() const noexcept {
    return InnerStorage ? InnerStorage->Generation : 0;
}

std::span<NodeId const> GraphDef::getStableTopo() const noexcept {
    return InnerStorage ? std::span<NodeId const>(InnerStorage->StableTopo) : std::span<NodeId const>{};
}

std::span<NodeId const> GraphDef::getSuccessors(NodeId const Node) const noexcept {
    if (!isValidNode(Node)) {
        return {};
    }
    uint32_t const Begin = InnerStorage->EdgeOffsets[Node.Index];
    uint32_t const End   = InnerStorage->EdgeOffsets[Node.Index + 1];
    return std::span<NodeId const>(InnerStorage->Edges.data() + Begin, End - Begin);
}

NodeDef const& GraphDef::getNode(NodeId const Node) const {
    assert(isValidNode(Node));
    return InnerStorage->Nodes[Node.Index];
}

std::string_view GraphDef::getNodeName(NodeId const Node) const noexcept {
    if (!isValidNode(Node)) {
        return {};
    }
    return InnerStorage->Nodes[Node.Index].Name;
}

bool GraphDef::isValidNode(NodeId const Node) const noexcept {
    return InnerStorage != nullptr && Node.Index < InnerStorage->Nodes.size() &&
           Node.Generation == InnerStorage->Generation;
}

uint32_t GraphDef::getIndegree(uint32_t const Index) const noexcept {
    assert(InnerStorage && Index < InnerStorage->Indegrees.size());
    return InnerStorage->Indegrees[Index];
}

// ============================ GraphRun ======================================

GraphRun::GraphRun(GraphDef const& Def)
    : Define(&Def) {
    assert(Def.isValid() && "GraphRun: 图定义必须有效");
    if (Def.isValid()) {
        RunCore = std::make_shared<task::GraphRunCore>(Def.InnerStorage);
    }
}

GraphRun::~GraphRun() = default;

GraphRun::GraphRun(GraphRun&& Other) noexcept
    : Define(std::exchange(Other.Define, nullptr))
    , RunCore(std::move(Other.RunCore)) {
}

GraphRun& GraphRun::operator=(GraphRun&& Other) noexcept {
    if (this != &Other) {
        Define  = std::exchange(Other.Define, nullptr);
        RunCore = std::move(Other.RunCore);
    }
    return *this;
}

bool GraphRun::isFinished() const noexcept {
    return Define != nullptr && RunCore != nullptr &&
           RunCore->CompletedCount.load(std::memory_order_acquire) == Define->getNodeCount();
}

uint32_t GraphRun::getCompletedCount() const noexcept {
    return RunCore ? RunCore->CompletedCount.load(std::memory_order_acquire) : 0;
}

std::stop_token GraphRun::getStopToken() const noexcept {
    return RunCore ? RunCore->StopSource.get_token() : std::stop_token{};
}

void GraphRun::requestStop() noexcept {
    if (RunCore) {
        RunCore->StopSource.request_stop();
    }
}

ENodeState GraphRun::getNodeState(NodeId const Node) const noexcept {
    assert(Define != nullptr && Define->isValidNode(Node));
    if (Define == nullptr || !Define->isValidNode(Node) || RunCore == nullptr) {
        return ENodeState::Cancelled;
    }
    return static_cast<ENodeState>(RunCore->States[Node.Index].State.load(std::memory_order_relaxed));
}

void GraphRun::doReset() {
    task::GraphRunCore& Core = *RunCore;
    uint32_t const NodeCount = Define->getNodeCount();
    Core.CompletedCount.store(0, std::memory_order_relaxed);
    // 在途计数清零: 上一轮 doRunSync 以其归零为返回条件, 队列中不存在
    // 跨轮遗留的迟到任务(无驱动者亲和除外 —— 该类轮次本就不会返回).
    Core.InFlightJobs.store(0, std::memory_order_relaxed);
    Core.Failures.clear();
    Core.TruncatedFailures = 0;
    Core.StopSource = std::stop_source{};
    // 执行代际: 动态依赖句柄携带; 本轮 RunId 同时打入每个节点的依赖字高
    // 32 位, 迟到归还按此校验丢弃. fetch_add 返回旧值, +1 即本轮新 id.
    uint32_t const RunId = Core.CurrentRunId.fetch_add(1, std::memory_order_relaxed) + 1;

    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        NodeRun& State = Core.States[Index];
        State.Pending.store(Define->getIndegree(Index), std::memory_order_relaxed);
        State.State.store(stateValue(ENodeState::Idle), std::memory_order_relaxed);
        // 依赖字: RunId<<32 | 0(计数清零), 代际与计数绑定为单一原子存储.
        State.ExtraDeps.store(packExtraDeps(RunId, 0), std::memory_order_relaxed);
        State.Propagated.store(0, std::memory_order_relaxed);
        // 载荷只写 weak_ptr: 不形成核心自引用环(执行期保活见 doRunSync).
        Core.JobDatas[Index] = task::NodeJobData{
            .Core = std::weak_ptr<task::GraphRunCore>(RunCore),
            .Node = NodeId{Index, Define->getGeneration()}};
    }
}

void GraphRun::enqueueReadyNodes() {
    task::GraphRunCore& Core = *RunCore;
    uint32_t const NodeCount = Define->getNodeCount();
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        NodeRun& State = Core.States[Index];
        if (State.Pending.load(std::memory_order_relaxed) != 0) {
            continue;
        }
        uint32_t Expected = stateValue(ENodeState::Idle);
        if (State.State.compare_exchange_strong(
                Expected, stateValue(ENodeState::Queued), std::memory_order_acq_rel)) {
            enqueueCore(Core, NodeId{Index, Define->getGeneration()});
        }
    }
}

void GraphRun::doCancelAll() noexcept {
    task::GraphRunCore& Core = *RunCore;
    uint32_t const NodeCount = Define->getNodeCount();
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        NodeRun& State = Core.States[Index];
        uint32_t Value = State.State.load(std::memory_order_relaxed);
        for (;;) {
            if (Value == stateValue(ENodeState::Idle) || Value == stateValue(ENodeState::Queued)) {
                if (State.State.compare_exchange_weak(
                        Value, stateValue(ENodeState::Cancelled),
                        std::memory_order_acq_rel, std::memory_order_relaxed)) {
                    Core.CompletedCount.fetch_add(1, std::memory_order_acq_rel);
                    Core.Progress.release();
                    break;
                }
            } else {
                // Running 自然完成后计数; 其余已终态
                break;
            }
        }
    }
}

GraphRunResult GraphRun::makeResult() const noexcept {
    GraphRunResult Result;
    task::GraphRunCore const& Core = *RunCore;
    uint32_t const NodeCount = Define->getNodeCount();

    // P1 修复: 计数以节点状态为准 —— ExecutedCount 只计成功完成,
    // Failed/Cancelled 各自独立统计, 与诊断采样(Failures, 上限 64)分离.
    for (uint32_t Index = 0; Index < NodeCount; ++Index) {
        uint32_t const Value = Core.States[Index].State.load(std::memory_order_relaxed);
        if (Value == stateValue(ENodeState::Done)) {
            ++Result.ExecutedCount;
        } else if (Value == stateValue(ENodeState::Failed)) {
            ++Result.FailedCount;
        } else if (Value == stateValue(ENodeState::Cancelled)) {
            ++Result.CancelledCount;
        }
    }
    Result.DurationMs = static_cast<double>(nowNanoseconds() - Core.RunStartNs) / 1000000.0;

    // 失败表在互斥锁内写入: 拷贝同样持锁, 消除无锁读的形式数据竞争(TSan)
    {
        std::lock_guard Lock(Core.FailureMutex);
        Result.Failures = Core.Failures;
        Result.TruncatedFailures = Core.TruncatedFailures;
    }
    Result.Succeeded = Result.FailedCount == 0 && Result.CancelledCount == 0 &&
                       Result.ExecutedCount == NodeCount &&
                       Core.CompletedCount.load(std::memory_order_acquire) == NodeCount;
    return Result;
}

GraphRunResult GraphRun::doRunSync(
    WorkerPool& Pool,
    std::stop_token Stop,
    std::optional<std::chrono::milliseconds> Timeout) {
    GraphRunResult Result;
    if (Define == nullptr || RunCore == nullptr) {
        Result.Succeeded = false;
        Result.Failures.push_back(makeGraphBuildError("run on invalid graph"));
        return Result;
    }

    task::GraphRunCore& Core = *RunCore;
    Core.ActivePool = &Pool;
    doReset();
    Core.RunStartNs = nowNanoseconds();
    enqueueReadyNodes();

    std::chrono::steady_clock::time_point const Deadline =
        Timeout.has_value() ? std::chrono::steady_clock::now() + *Timeout
                            : std::chrono::steady_clock::time_point::max();
    bool TimeoutFired = false;

    uint32_t SpinBudget = RunSyncSpinBudget;
    // 返回条件: 全部节点终态 且 在途任务归零 —— 后者保证返回后不存在仍
    // 指向 JobDatas 的迟到任务(核心可随 GraphRun 安全销毁, 见
    // GraphRunCore::InFlightJobs). 等待循环中的 pumpNamed(Main) 会同时
    // 执行图外引擎的 Main 队列任务(每轮至多 WorkerPoolNamedDrainBound 个)
    // —— 引擎初始化期无图外 Main 任务, 属既有设计(见 requestStop 排空语义).
    while (!isFinished() || Core.InFlightJobs.load(std::memory_order_acquire) != 0) {
        // P1 修复: requestStop() 经内部 stop_source 独立生效 —— 外部 stop 与
        // 内部请求任一成立即触发取消(不再依赖外部 token/超时).
        if (Stop.stop_requested() || Core.StopSource.stop_requested() ||
            (Timeout.has_value() && std::chrono::steady_clock::now() >= Deadline)) {
            if (Timeout.has_value() && !Stop.stop_requested() &&
                !Core.StopSource.stop_requested() && !TimeoutFired &&
                std::chrono::steady_clock::now() >= Deadline) {
                TimeoutFired = true;
                // 超时诊断: 记录未终态节点名(有界), 取消全部未运行节点
                std::string Stuck;
                uint32_t const NodeCount = Define->getNodeCount();
                for (uint32_t Index = 0; Index < NodeCount && Stuck.size() < 256; ++Index) {
                    uint32_t const Value = Core.States[Index].State.load(std::memory_order_relaxed);
                    if (Value == stateValue(ENodeState::Idle) || Value == stateValue(ENodeState::Queued) ||
                        Value == stateValue(ENodeState::Running)) {
                        if (!Stuck.empty()) {
                            Stuck += ", ";
                        }
                        Stuck += "'";
                        Stuck += Core.Storage->Nodes[Index].Name;
                        Stuck += "'";
                    }
                }
                {
                    std::lock_guard Lock(Core.FailureMutex);
                    if (Core.Failures.size() < MaxRecordedFailures) {
                        Core.Failures.push_back(
                            makeTimeoutError("doRunSync timeout; non-terminal nodes: " + Stuck));
                    } else {
                        ++Core.TruncatedFailures;
                    }
                }
            }
            // 取消全部未运行节点, 继续循环等待 Running 排空与在途任务退出
            requestStop();
            doCancelAll();
        }
        Pool.pumpNamed(ENamedThread::Main);
        if (Pool.tryExecuteOne()) {
            SpinBudget = RunSyncSpinBudget;
            continue;
        }
        if (isFinished() && Core.InFlightJobs.load(std::memory_order_acquire) == 0) {
            break;
        }
        if (SpinBudget != 0) {
            --SpinBudget;
            relax();
            continue;
        }
        // 终态计数即释放 Progress 信号: 优先被即时唤醒, 超时轮询仅作兜底
        (void)Core.Progress.try_acquire_for(RunSyncSleepStep);
        SpinBudget = RunSyncSpinBudget;
    }

    Core.ActivePool = nullptr;
    return makeResult();
}

// ============================ JobContext / ExtraDependency ===================

std::stop_token JobContext::getStopToken() const noexcept {
    return Core->StopSource.get_token();
}

ExtraDependency JobContext::addExtraDependency() {
    NodeRun& State = Core->States[Node.Index];
    assert(State.State.load(std::memory_order_acquire) == stateValue(ENodeState::Running) &&
           "addExtraDependency: 动态依赖只能在节点 Running 期间挂载");
    // CAS 循环: 在依赖字当前 RunId 之下递增计数(低 32 位). 句柄携带 RunId,
    // release 侧按同一 RunId 原子地比对并递减 —— 代际与计数永不分离.
    uint64_t Word = State.ExtraDeps.load(std::memory_order_relaxed);
    for (;;) {
        uint32_t const RunId = getExtraDepsRunId(Word);
        if (State.ExtraDeps.compare_exchange_weak(
                Word, Word + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return ExtraDependency{Core, Node.Index, RunId};
        }
    }
}

void* JobContext::getUser() const noexcept {
    return Core->Storage->Nodes[Node.Index].User;
}

ENodeState JobContext::getNodeState(NodeId const Target) const noexcept {
    assert(Target.Index < Core->Storage->Nodes.size() &&
           Target.Generation == Core->Storage->Generation &&
           "JobContext::getNodeState: 句柄越界或代际不匹配");
    return static_cast<ENodeState>(Core->States[Target.Index].State.load(std::memory_order_relaxed));
}

void ExtraDependency::release() const noexcept {
    if (Core == nullptr) {
        return;
    }
    NodeRun& State = Core->States[NodeIndex];
    // 代际比对与计数扣减合并为同一原子字上的 CAS: 迟到的归还(上一轮执行)
    // 其 RunId 与本轮依赖字高 32 位不匹配, 直接丢弃, 绝不扣减本轮复用的计数.
    uint64_t Word = State.ExtraDeps.load(std::memory_order_acquire);
    for (;;) {
        if (getExtraDepsRunId(Word) != RunId) {
            return;   // 迟到归还: 代际不匹配, 丢弃
        }
        uint32_t const Count = getExtraDepsCount(Word);
        // 防御: 计数已归零的重复归还按 no-op 处理, 不传播也不下溢.
        uint64_t const NewWord = (Count == 0) ? Word : Word - 1;
        if (State.ExtraDeps.compare_exchange_weak(
                Word, NewWord, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (Count == 1) {
                // 最后一个归还且节点已完成: 补触发后继传播(Propagated 认领恰好一次)
                if (State.State.load(std::memory_order_acquire) == stateValue(ENodeState::Done) &&
                    State.Propagated.exchange(1, std::memory_order_acq_rel) == 0) {
                    propagateSuccessCore(*Core, NodeIndex);
                }
            }
            return;
        }
    }
}

} // namespace infra
