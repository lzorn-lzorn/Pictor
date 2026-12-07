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

namespace pictor::infra::task {

// 显式实例化: 强制公共模板的全体非模板成员被完整编译
template class pictor::infra::Task<void>;
template class pictor::infra::Task<int>;
template class pictor::infra::Task<std::expected<void, pictor::infra::TaskError>>;
template struct TaskAwaiter<void>;
template struct TaskAwaiter<int>;
template struct TaskAwaiter<std::expected<void, pictor::infra::TaskError>>;

namespace {

[[maybe_unused]] pictor::infra::Task<int> smokeInt() { co_return 42; }

[[maybe_unused]] pictor::infra::Task<void> smokeVoid() { co_return; }

[[maybe_unused]] pictor::infra::Task<std::expected<void, pictor::infra::TaskError>> smokeExpected(bool const Fail) {
    if (Fail) {
        co_return std::unexpected(makeCancelledError("smoke"));
    }
    co_return {};
}

[[maybe_unused]] pictor::infra::Task<std::expected<void, pictor::infra::TaskError>> smokeAwaitChain() {
    auto First = smokeExpected(false);
    std::expected<void, pictor::infra::TaskError> Result = co_await std::move(First);
    if (!Result) {
        co_return Result;
    }
    auto Second = smokeInt();
    int const Value = co_await std::move(Second);
    co_return (Value == 42) ? std::expected<void, pictor::infra::TaskError>{}
                            : std::unexpected(makeScopeFailedError("smoke"));
}

[[maybe_unused]] pictor::infra::Task<std::expected<void, pictor::infra::TaskError>> smokeScope(WorkerPool& Pool) {
    TaskScope Scope(Pool);
    Scope.spawn([]() -> pictor::infra::Task<std::expected<void, pictor::infra::TaskError>> { co_return {}; });
    co_return co_await Scope.join();
}

[[maybe_unused]] pictor::infra::Task<std::expected<void, pictor::infra::TaskError>> smokeParallelFor(WorkerPool& Pool) {
    co_return co_await parallelFor(Pool, 64, [](size_t) {}, 8);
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

} // namespace

} // namespace pictor::infra::task
