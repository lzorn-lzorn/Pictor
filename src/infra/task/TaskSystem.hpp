#pragma once
// ============================================================================
// TaskSystem.hpp — 任务系统统一对外入口(umbrella header)
// ============================================================================
//
// 任务系统全部公共头文件的一站式入口: 使用者只需包含本头文件即可获得
// 完整的任务系统公共 API:
//   * Job.hpp        —— 线程池统一可执行单元(函数式 / 协程桥接);
//   * TaskError.hpp  —— 业务错误类型(错误码 + 可读上下文, 值通道);
//   * TraceRing.hpp  —— 每线程定长无锁追踪环形缓冲(观测层);
//   * Task.hpp       —— C++20 协程任务(惰性启动 / 对称转移 / 单消费者);
//   * WorkerPool.hpp —— work-stealing 线程池(优先级 injector + 命名线程队列);
//   * TaskScope.hpp  —— 结构化并发作用域(TaskScope / parallelFor / 取消检查点);
//   * TaskGraph.hpp  —— 任务依赖图内核(GraphBuilder / GraphDef / GraphRun).
//
// 刻意不包含的仅限内部实现(位于 impl/ 目录, 命名空间 pictor::infra::task):
//   * impl/WorkStealingDeque.hpp —— Chase-Lev 双端队列(仅供 WorkerPool 内部);
//   * impl/TaskImpl.hpp / TaskScopeImpl.hpp / TaskErrorImpl.hpp —— 各公开
//     头文件的实现细节(经对应公开头文件传递包含);
//   * impl/ 下的 .cpp 实现文件。
//
// 全部公共 API 位于命名空间 pictor::infra(与 devnote.md 约定一致);
// pictor::infra::task 仅承载内部实现, 不对外暴露。
// 各组件头自身完整包含其依赖, 此处按依赖自底向上排列.

#include <infra/task/Job.hpp>
#include <infra/task/TaskError.hpp>
#include <infra/task/TraceRing.hpp>
#include <infra/task/Task.hpp>
#include <infra/task/WorkerPool.hpp>
#include <infra/task/TaskScope.hpp>
#include <infra/task/TaskGraph.hpp>
