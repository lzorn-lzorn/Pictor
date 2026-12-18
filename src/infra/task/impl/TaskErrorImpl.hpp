#pragma once
// ============================================================================
// TaskErrorImpl.hpp — TaskError 内部实现(std::error_category 单例)
// ============================================================================
//
// 内部实现(命名空间 infra::task): 不直接对外, 由公开头 TaskError.hpp
// 引入, 用于支撑公开工厂函数的 inline 定义.

#include <system_error>

namespace infra::task {

/**
 * @brief pictor.task 错误类别(std::error_category).
 */
class TaskErrorCategory final : public std::error_category {
public:
    /**
     * @brief 类别名.
     */
    [[nodiscard]] char const* name() const noexcept override { return "pictor.task"; }

    /**
     * @brief 把类别内错误码转为可读消息.
     */
    [[nodiscard]] std::string message(int const Value) const override {
        switch (static_cast<ETaskErrorCode>(Value)) {
            case ETaskErrorCode::Cancelled:   return "cancelled";
            case ETaskErrorCode::NodeFailed:  return "node failed";
            case ETaskErrorCode::GraphBuild:  return "graph build failed";
            case ETaskErrorCode::ScopeFailed: return "task scope failed";
            case ETaskErrorCode::Timeout:     return "timeout";
            case ETaskErrorCode::QuitRequested: return "quit requested";
            default:                          return "unknown task error";
        }
    }
};

/**
 * @brief 获取进程级 pictor.task 错误类别单例.
 * @note 函数内静态, 首次使用时构造.
 */
[[nodiscard]] inline std::error_category const& getTaskErrorCategory() noexcept {
    static TaskErrorCategory GTaskErrorCategory;
    return GTaskErrorCategory;
}

} // namespace infra::task
