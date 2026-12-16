//
// TaskSmoke.cpp — 模板实例化冒烟 TU
//
// 公共模板(Task/TaskAwaiter/TaskScope/parallelFor)主体位于头文件, 若没有 TU
// 实例化它们, 模板错误要到用户代码首次使用时才暴露. 本 TU 在每次构建中
// 显式实例化公共模板 + 真实协程函数, 使全部模板代码持续接受编译验证
// (函数不被调用, 仅参与编译).
//
// 本 TU 统一经 TaskSystem.hpp(任务系统对外入口)包含全部公共头文件,
// 顺带保证该入口头文件每次构建都独立通过编译(无缺头/顺序依赖问题).
//

#include <expected>

#include <infra/task/TaskSystem.hpp>

// 显式实例化: 强制公共模板的全体非模板成员被完整编译.
// infra::Task<T> 位于 namespace infra, 显式实例化必须出现在其外围命名空间
// (此处为全局作用域)内; 若放在 infra::task 内会触发
// "explicit instantiation not in a namespace enclosing the template" 错误.
template class infra::Task<void>;
template class infra::Task<int>;
template class infra::Task<std::expected<void, infra::TaskError>>;

namespace infra::task {

// TaskAwaiter 位于 infra::task, 可直接在本命名空间内实例化.
// 注意不实例化 TaskAwaiter<void>: void 已有显式特化, 对主模板的显式实例化
// 是无操作(并触发 -Winstantiation-after-specialization); 主模板由下面的
// int / std::expected 实例化覆盖, void 特化则由 smokeVoid 等协程函数编译期
// 校验.
template struct TaskAwaiter<int>;
template struct TaskAwaiter<std::expected<void, infra::TaskError>>;

namespace {

[[maybe_unused]] infra::Task<int> smokeInt() { co_return 42; }

[[maybe_unused]] infra::Task<void> smokeVoid() { co_return; }

[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeExpected(bool const Fail) {
    if (Fail) {
        co_return std::unexpected(makeCancelledError("smoke"));
    }
    co_return {};
}

[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeAwaitChain() {
    auto First = smokeExpected(false);
    std::expected<void, infra::TaskError> Result = co_await std::move(First);
    if (!Result) {
        co_return Result;
    }
    auto Second = smokeInt();
    int const Value = co_await std::move(Second);
    co_return (Value == 42) ? std::expected<void, infra::TaskError>{}
                            : std::unexpected(makeScopeFailedError("smoke"));
}

[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeScope(WorkerPool& Pool) {
    TaskScope Scope(Pool);
    Scope.spawn([]() -> infra::Task<std::expected<void, infra::TaskError>> { co_return {}; });
    co_return co_await Scope.join();
}

[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeParallelFor(WorkerPool& Pool) {
    co_return co_await doParallelFor(Pool, 64, [](size_t) {}, 8);
}

// 延迟模式 API 面的编译期校验(函数不被调用, 不启动任何线程):
// 默认构造 → initialize(Config) → 谓词/查询全部参与编译.
[[maybe_unused]] void smokeDeferredPool(WorkerPoolConfig Config) {
    WorkerPool Deferred;
    [[maybe_unused]] bool const Started = Deferred.initialize(Config);
    [[maybe_unused]] bool const Ready = Deferred.isInitialized() && !Deferred.isStopping();
    [[maybe_unused]] size_t const Workers = Deferred.getWorkerCount();
    (void)Started;
    (void)Ready;
    (void)Workers;
}

// fromCallable 恰好一次认领协议的编译期校验(函数不被调用, 不执行任何任务):
// 载荷布局(原子认领标志 + 闭包)、聚合初始化、平凡拷贝的重复票据路径.
[[maybe_unused]] void smokeFromCallable() {
    Job const First = Job::fromCallable([] { /* noop */ });
    Job const Second = First;   // 平凡拷贝: 重复票据提交必须安全(恰好一次执行)
    (void)Second;
}

// Future/Promise 端口协议的编译期校验(不执行: 仅实例化模板路径).
[[maybe_unused]] infra::Promise<int> smokeFutureProducer() {
    infra::Promise<int> P;
    (void)P.setValue(42);
    return P;
}

[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeFutureConsumer() {
    auto P = smokeFutureProducer();
    auto const Value = co_await P.getFuture();
    if (!Value) {
        co_return std::unexpected(Value.error());
    }
    co_return {};
}

// Fiber 类型的编译期校验(不执行: 不切换上下文, 不触碰栈).
[[maybe_unused]] void smokeFiber() {
    infra::Fiber<infra::TaskSystemFiberStackBytes> Fiber;
    Fiber.reset([] { /* noop */ });
    (void)Fiber.getState();
}

// FlowGraph 构建期路径的编译期校验(不执行: 只验证模板/类型戳/接线 API).
[[maybe_unused]] infra::Task<std::expected<void, infra::TaskError>> smokeNodeFn(NodeContext& Ctx) {
    (void)Ctx.getOutput<int>(0).setValue(1);
    co_return {};
}

[[maybe_unused]] void smokeFlowGraph() {
    infra::FlowGraph Graph("smoke");
    auto& A = Graph.addNode("A", &smokeNodeFn);
    A.addOutput<int>(0);
    auto& B = Graph.addNode("B", &smokeNodeFn);
    B.addOutput<int>(0);
    B.addInput<int>(0, A, 0);
    (void)Graph.build();
}

// TaskSystem 入口面的编译期校验(不执行: 不初始化单例、不启动线程).
[[maybe_unused]] void smokeTaskSystemSurface() {
    auto& System = infra::TaskSystem::self();
    (void)System.isInitialized();
    (void)System.isStopping();
    (void)System.pool();
}

// 公开并行三原语的强制实例化(不执行): CI 可捕获转发目标改名/签名回归等
// "模板从未被实例化"类错误.
[[maybe_unused]] void smokeParallelPrimitives() {
    auto& System = infra::TaskSystem::self();
    [[maybe_unused]] auto For = System.parallelFor(size_t{4}, [](size_t) {}, size_t{1});
    [[maybe_unused]] auto Invoke = System.doParallelInvoke(
        [] { return 1; },
        [] { return 2.0; });
    [[maybe_unused]] auto Reduce = System.doParallelReduce<int>(
        8, 0, [](size_t I) { return static_cast<int>(I); },
        [](int A, int B) { return A + B; }, 2);
}

} // namespace

} // namespace infra::task
