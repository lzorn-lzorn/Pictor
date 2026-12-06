#pragma once
// ============================================================================
// TaskGraph.hpp — 任务依赖图内核(GraphDef / GraphRun)
// ============================================================================
//
// 图定义与执行分离:
//   * GraphDef: 构建后只读、不可变, 可跨帧/跨线程共享(扁平边表 + 稳定拓扑序);
//   * GraphRun: 单次执行状态(前置计数 / 节点状态 / 动态依赖 / 失败表),
//     状态数组持久分配、每次执行原位重置.
//
// 核心不变量:
//   * 前置计数: 完成传播时一次 fetch_sub 判定就绪, 减到 1 的线程负责入队;
//   * 节点状态单向推进 Idle → Queued → Running → Done/Failed/Cancelled;
//   * 成功传播恰好一次: 动态依赖(DontCompleteUntil)与完成竞态经 Propagated
//     槽 CAS 认领, 无重复传播;
//   * 失败传播: 从失败节点出发 BFS 取消全部可达后继(Queued/Idle), Running
//     节点不可抢占(非抢占式), 自然完成后其传播对已取消后继无效;
//   * 终态计数(completeNode)是每个执行路径对运行状态的【最后一次访问】:
//     计数到达节点总数时, 任何线程都不再触碰运行状态 —— 调用方看到
//     isFinished() 后销毁 GraphRun/GraphDef 无悬空;
//   * 迟到的已取消任务(stale job): 执行核心 GraphRunCore 由任务负载
//     shared_ptr 持有, 任务入口先 CAS Queued→Running, 失败即返回, 不解引用
//     已结束的执行;
//   * NodeId 带代际: 图重建后旧句柄被拒绝, 不产生野指针.
//
// 调度: 节点经 WorkerPool 执行; 亲和 Any 走池, Main 等命名线程走命名队列
// (由 doRunSync 主循环 pumpNamed 驱动). 函数式节点为主, 协程任务经
// Job::fromCoroutine 与池桥接.

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <infra/task/TaskError.hpp>
#include <infra/task/WorkerPool.hpp>

namespace pictor::infra::task {

class GraphDef;
class GraphRun;

/**
 * @brief 图节点句柄(下标 + 代际).
 * @note 代际校验: 图重建后旧句柄的 generation 不匹配, 一律拒绝.
 */
struct NodeId {
    uint32_t Index      = 0;
    uint32_t Generation = 0;

    friend bool operator==(NodeId const&, NodeId const&) = default;
};

/**
 * @brief 节点执行状态.
 */
enum class ENodeState : uint8_t {
    Idle      = 0,   // 尚未就绪
    Queued    = 1,   // 已入队等待执行
    Running   = 2,   // 执行中(不可抢占)
    Done      = 3,   // 成功完成
    Failed    = 4,   // 执行失败(已触发可达后继取消)
    Cancelled = 5,   // 被取消(上游失败 / 外部 stop)
};

namespace detail { struct GraphRunCore; }

/**
 * @brief 节点执行上下文(传给 NodeJobFn).
 * @note 持有执行核心的 shared_ptr: 节点运行期间核心必存活; 该上下文不
 *       持有 GraphRun 裸指针, 迟到的已取消任务不使用它.
 */
struct JobContext {
    std::shared_ptr<detail::GraphRunCore> Core;
    NodeId Node;

    /**
     * @brief 当前执行的取消令牌.
     */
    [[nodiscard]] std::stop_token getStopToken() const noexcept;

    /**
     * @brief 挂载一个动态依赖(DontCompleteUntil): 未归还前本节点不向
     *        后继传播完成.
     * @note 仅在节点 Running 期间合法(debug 断言); 通常由异步资源
     *       (IO / 流式加载)完成回调归还.
     */
    [[nodiscard]] struct ExtraDependency addExtraDependency();

    /**
     * @brief 读取节点声明期挂载的用户数据.
     */
    [[nodiscard]] void* getUser() const noexcept;

    /**
     * @brief 读取任意节点的当前状态(诊断/断言用).
     */
    [[nodiscard]] ENodeState getNodeState(NodeId Target) const noexcept;
};

/**
 * @brief 动态依赖句柄(addExtraDependency 的归还凭证).
 * @note 可跨线程归还; 持有执行核心的 shared_ptr, 即使本次执行已结束
 *       (迟到的归还)也不会悬空. 携带 RunId 代际: release 时与核心的当前
 *       执行 id 比对, 迟到的归还不会污染下一轮 GraphRun 复用的状态.
 */
struct ExtraDependency {
    std::shared_ptr<detail::GraphRunCore> Core;
    uint32_t NodeIndex = 0;
    uint32_t RunId = 0;

    /**
     * @brief 谓词: 句柄是否有效.
     */
    [[nodiscard]] bool isValid() const noexcept { return Core != nullptr; }

    /**
     * @brief 归还动态依赖; 最后一个归还且节点已完成后补触发后继传播.
     * @note 迟到(跨执行)归还按 RunId 校验后丢弃.
     */
    void release() const noexcept;
};

/**
 * @brief 图节点执行函数: 返回 std::expected(业务错误走值通道).
 * @note 裸函数指针(无捕获): 节点状态经 GraphNodeOptions::User 通道携带
 *       (图不拥有 User, 调用方须保证其活过全部执行); 需要捕获式节点请
 *       使用 User + 静态函数, 或提交协程任务(Job::fromCoroutine).
 */
using NodeJobFn = std::expected<void, TaskError> (*)(JobContext&);

/**
 * @brief 图节点定义(只读, 构建后不可变).
 */
struct NodeDef {
    char const*  Name      = nullptr;   // 静态名(指向 GraphStorage 名字域, 稳定)
    NodeJobFn    Fn        = nullptr;
    void*        User      = nullptr;   // 用户数据(图不拥有; 生命周期由调用方保证)
    EPriority    Priority  = EPriority::Normal;
    ENamedThread Affinity  = ENamedThread::Any;
    uint32_t     TopoDepth = 0;         // 稳定拓扑层(最长依赖链深度)
};

/**
 * @brief 单次执行中的节点状态(持久分配, 每次执行原位重置).
 */
struct NodeRun {
    std::atomic<int32_t>  Pending{0};     // 剩余未完成前置
    std::atomic<uint32_t> State{0};       // ENodeState 底层值
    std::atomic<uint32_t> ExtraDeps{0};   // 动态依赖计数(DontCompleteUntil)
    std::atomic<uint32_t> Propagated{0};  // 成功传播认领标记(恰好一次)
};

/**
 * @brief 一次图执行的结果汇总.
 */
struct GraphRunResult {
    bool                    Succeeded      = true;
    uint32_t                ExecutedCount  = 0;   // 实际执行(成功完成)的节点数
    uint32_t                FailedCount    = 0;
    uint32_t                CancelledCount = 0;
    uint32_t                TruncatedFailures = 0; // 因上限被丢弃的失败详情条数
    double                  DurationMs     = 0.0;
    std::vector<TaskError>  Failures;             // 失败详情(上限 64 条)
};

/**
 * @brief 建图节点选项.
 */
struct GraphNodeOptions {
    EPriority    Priority = EPriority::Normal;
    ENamedThread Affinity = ENamedThread::Any;
    void*        User     = nullptr;
};

namespace detail {

/**
 * @brief 图存储(节点/边/名字的持有者; GraphDef 为视图).
 * @note 纯不可变数据: 执行状态(NodeRun)位于每次执行的 GraphRunCore,
 *       因此同一 GraphDef 可由多个 GraphRun 并发执行, 无数据竞争.
 *       执行核心 GraphRunCore 亦共享本存储: 迟到的已取消任务仍可安全
 *       读取节点状态与定义, 不会悬空.
 */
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

} // namespace detail

/**
 * @brief 图构建器(单次使用: 构建后不可再修改).
 */
class GraphBuilder {
public:
    /**
     * @brief 构造构建器.
     * @param DebugName std::string_view  图名(诊断用).
     */
    explicit GraphBuilder(std::string_view DebugName = {});

    ~GraphBuilder();

    GraphBuilder(GraphBuilder const&) = delete;
    GraphBuilder& operator=(GraphBuilder const&) = delete;

    /**
     * @brief 添加节点.
     * @param Name std::string_view  节点名(须唯一, build 时校验).
     * @param Fn NodeJobFn  执行函数(须非空).
     * @param Options GraphNodeOptions  优先级/亲和/用户数据.
     * @return NodeId  节点句柄.
     */
    [[nodiscard]] NodeId addNode(std::string_view Name, NodeJobFn Fn, GraphNodeOptions Options = {});

    /**
     * @brief 添加依赖边: To 依赖 From(From 完成后 To 才可运行).
     * @param From NodeId  上游.
     * @param To NodeId  下游.
     */
    void addDependency(NodeId From, NodeId To);

    /**
     * @brief 构建图定义: 校验(环/重名/空函数) + 稳定拓扑序 + 扁平边表.
     * @return GraphDef  构建失败时 isValid() == false, 原因经 getBuildError() 读取.
     */
    [[nodiscard]] GraphDef build();

private:
    struct Impl;
    std::unique_ptr<Impl> Impl_;
};

/**
 * @brief 不可变图定义(跨帧/跨线程共享的视图).
 */
class GraphDef {
public:
    GraphDef() = default;

    /**
     * @brief 谓词: 是否构建成功(构建失败时仍可经 getBuildError 读原因).
     */
    [[nodiscard]] bool isValid() const noexcept {
        return Storage_ != nullptr && Storage_->BuildError.empty();
    }

    /**
     * @brief 构建失败原因(成功时为空).
     */
    [[nodiscard]] std::string_view getBuildError() const noexcept;

    /**
     * @brief 节点数量.
     */
    [[nodiscard]] uint32_t getNodeCount() const noexcept;

    /**
     * @brief 图代际(用于 NodeId 校验).
     */
    [[nodiscard]] uint32_t getGeneration() const noexcept;

    /**
     * @brief 稳定拓扑序.
     */
    [[nodiscard]] std::span<NodeId const> getStableTopo() const noexcept;

    /**
     * @brief 节点的后继列表.
     * @param Node NodeId  源节点.
     */
    [[nodiscard]] std::span<NodeId const> getSuccessors(NodeId Node) const noexcept;

    /**
     * @brief 节点定义(debug 断言句柄有效).
     */
    [[nodiscard]] NodeDef const& getNode(NodeId Node) const;

    /**
     * @brief 节点名字(无效句柄返回空).
     */
    [[nodiscard]] std::string_view getNodeName(NodeId Node) const noexcept;

    /**
     * @brief 谓词: 句柄是否有效(下标 + 代际).
     */
    [[nodiscard]] bool isValidNode(NodeId Node) const noexcept;

    /**
     * @brief 节点入度(按物理下标).
     */
    [[nodiscard]] uint32_t getIndegree(uint32_t Index) const noexcept;

private:
    friend class GraphBuilder;
    friend class GraphRun;
    std::shared_ptr<detail::GraphStorage const> Storage_;
};

/**
 * @brief 一次图执行(GraphRun).
 * @note 可移动不可拷贝; doRunSync 阻塞至全部节点终态后返回, 此后才可销毁.
 *       执行核心经 shared_ptr 与在途任务共享: 即使销毁后仍有迟到的已取消
 *       任务进入, 它们也只做一次 CAS 检查即退出, 不悬空.
 */
class GraphRun {
public:
    /**
     * @brief 从图定义构造执行实例.
     * @param Def GraphDef const&  图定义(须有效).
     */
    explicit GraphRun(GraphDef const& Def);

    ~GraphRun();

    GraphRun(GraphRun&& Other) noexcept;
    GraphRun& operator=(GraphRun&& Other) noexcept;
    GraphRun(GraphRun const&) = delete;
    GraphRun& operator=(GraphRun const&) = delete;

    /**
     * @brief 图定义.
     * @note 移动后的 GraphRun 不持有图定义: 除重新赋值/析构外任何调用
     *       均为契约违反(debug 断言).
     */
    [[nodiscard]] GraphDef const& getDef() const noexcept {
        assert(Def_ != nullptr && "moved-from GraphRun");
        return *Def_;
    }

    /**
     * @brief 谓词: 是否全部节点到达终态.
     */
    [[nodiscard]] bool isFinished() const noexcept;

    /**
     * @brief 已到达终态的节点数.
     */
    [[nodiscard]] uint32_t getCompletedCount() const noexcept;

    /**
     * @brief 当前执行的取消令牌.
     * @note 令牌仅【本次执行】有效: doReset 每次执行都会重建 stop_source,
     *       运行前取得的 token 不跨执行生效; 请在各节点 JobContext 内获取.
     */
    [[nodiscard]] std::stop_token getStopToken() const noexcept;

    /**
     * @brief 请求取消: 全部未运行节点标记 Cancelled(运行中节点自然排空).
     */
    void requestStop() noexcept;

    /**
     * @brief 读取节点状态(debug 断言句柄有效).
     */
    [[nodiscard]] ENodeState getNodeState(NodeId Node) const noexcept;

    /**
     * @brief 同步执行整张图(主线程等待语义: 泵 Main 命名队列 + 帮忙执行).
     * @param Pool WorkerPool&  执行线程池.
     * @param Stop std::stop_token  外部取消(触发全图取消后等待运行中节点排空).
     * @param Timeout std::optional<std::chrono::milliseconds>  可选超时:
     *       超时后记录失败、取消全部未运行节点并继续排空运行中节点后返回
     *       (失败详情含未终态节点名, 便于死锁诊断). 注意非抢占式模型无法
     *       强制终止 Running 节点: 若某 Running 节点永不返回, 本函数仍会
     *       阻塞.
     * @return GraphRunResult  结果汇总.
     */
    [[nodiscard]] GraphRunResult doRunSync(
        WorkerPool& Pool,
        std::stop_token Stop = {},
        std::optional<std::chrono::milliseconds> Timeout = std::nullopt);

private:
    /**
     * @brief 重置单次执行状态(前置计数/状态/动态依赖/失败表).
     */
    void doReset();

    /**
     * @brief 把全部前置已满足的节点入队.
     */
    void enqueueReadyNodes();

    /**
     * @brief 取消全部未运行节点(外部 stop).
     */
    void doCancelAll() noexcept;

    /**
     * @brief 填充结果汇总.
     */
    [[nodiscard]] GraphRunResult makeResult() const noexcept;

    GraphDef const* Def_ = nullptr;
    std::shared_ptr<detail::GraphRunCore> Core_;
};

} // namespace pictor::infra::task
