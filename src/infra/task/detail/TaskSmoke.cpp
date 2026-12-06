//
// TaskSmoke.cpp — 模板实例化冒烟 TU
//
// 公共模板(Task/TaskAwaiter/TaskScope/parallelFor)主体位于头文件, 若没有 TU
// 实例化它们, 模板错误要到用户代码首次使用时才暴露. 本 TU 在每次构建中
// 显式实例化公共模板 + 真实协程函数, 使全部模板代码持续接受编译验证
// (函数不被调用, 仅参与编译).
//

#include <expected>

#include <infra/task/Task.hpp>
#include <infra/task/TaskGraph.hpp>
#include <infra/task/TaskScope.hpp>

namespace pictor::infra::task::detail {

// 显式实例化: 强制公共模板的全体非模板成员被完整编译
template class Task<void>;
template class Task<int>;
template class Task<std::expected<void, TaskError>>;
template struct TaskAwaiter<void>;
template struct TaskAwaiter<int>;
template struct TaskAwaiter<std::expected<void, TaskError>>;

namespace {

[[maybe_unused]] Task<int> smokeInt() { co_return 42; }

[[maybe_unused]] Task<void> smokeVoid() { co_return; }

[[maybe_unused]] Task<std::expected<void, TaskError>> smokeExpected(bool const Fail) {
    if (Fail) {
        co_return std::unexpected(makeCancelledError("smoke"));
    }
    co_return {};
}

[[maybe_unused]] Task<std::expected<void, TaskError>> smokeAwaitChain() {
    auto First = smokeExpected(false);
    std::expected<void, TaskError> Result = co_await std::move(First);
    if (!Result) {
        co_return Result;
    }
    auto Second = smokeInt();
    int const Value = co_await std::move(Second);
    co_return (Value == 42) ? std::expected<void, TaskError>{}
                            : std::unexpected(makeScopeFailedError("smoke"));
}

[[maybe_unused]] Task<std::expected<void, TaskError>> smokeScope(WorkerPool& Pool) {
    TaskScope Scope(Pool);
    Scope.spawn([]() -> Task<std::expected<void, TaskError>> { co_return {}; });
    co_return co_await Scope.join();
}

[[maybe_unused]] Task<std::expected<void, TaskError>> smokeParallelFor(WorkerPool& Pool) {
    co_return co_await parallelFor(Pool, 64, [](size_t) {}, 8);
}

} // namespace

} // namespace pictor::infra::task::detail
