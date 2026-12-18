#pragma once
// ============================================================================
// TaskError.hpp — 任务系统业务层错误类型(公开接口)
// ============================================================================
//
// 任务系统遵循"业务错误走值通道、基础设施错误 fatal"的约定:
//   * 业务层(图节点失败 / 取消 / 超时 / 作用域失败)统一经 std::expected
//     <T, TaskError> 传播, 与是否启用异常无关;
//   * 基础设施层(不变量破坏 / 池耗尽)沿用 infra/common/Exception.hpp 的
//     throwXXX / terminate 语义(-fno-exceptions 构建下终止).
//
// 命名: 类型大驼峰, 枚举 E- 前缀, 函数小驼峰动词开头(devnote.md).
// 内部实现(std::error_category 单例)位于 impl/TaskErrorImpl.hpp,
// 命名空间 infra::task, 不对外暴露.

#include <cstdint>
#include <string>
#include <system_error>

namespace infra {

/**
 * @brief 任务系统业务错误码.
 * @note 业务错误码, 非基础设施错误; 后者直接 fatal, 不进入本通道.
 */
enum class ETaskErrorCode : uint8_t {
    None        = 0,
    Cancelled   = 1,   // 取消(结构化并发作用域 / 图取消 / 外部 stop_token)
    NodeFailed  = 2,   // 图节点执行失败
    GraphBuild  = 3,   // 图构建失败(环 / 重名 / 坏句柄)
    ScopeFailed = 4,   // TaskScope 子任务失败
    Timeout     = 5,   // 超时
    QuitRequested = 6, // 退出请求(主循环停止的正常原因, 非故障)
};

/**
 * @brief 任务系统业务错误: 错误码 + 可读上下文.
 * @note 值语义; 经 std::expected<T, TaskError> 传播, 不抛异常.
 */
struct TaskError {
    std::error_code Code;
    std::string     Message;

    /**
     * @brief 谓词: 是否成功(错误码为空).
     */
    [[nodiscard]] bool isOk() const noexcept { return !Code; }

    /**
     * @brief 谓词: 是否失败(非空错误码).
     */
    [[nodiscard]] bool isFailed() const noexcept { return static_cast<bool>(Code); }

    explicit operator bool() const noexcept { return isFailed(); }

    /**
     * @brief 相等比较: 仅按错误码(类别 + 值)比较, 文案不参与 ——
     *        错误归类语义上以码为准; 需要比较文案时显式比较 Message.
     */
    friend bool operator==(TaskError const& Left, TaskError const& Right) noexcept {
        return Left.Code == Right.Code;
    }
};

/**
 * @brief 把 ETaskErrorCode 转换为 std::error_code.
 */
[[nodiscard]] std::error_code makeTaskErrorCode(ETaskErrorCode Code) noexcept;

/**
 * @brief 构造取消错误.
 */
[[nodiscard]] TaskError makeCancelledError(std::string Message = {});

/**
 * @brief 构造图节点失败错误.
 */
[[nodiscard]] TaskError makeNodeFailedError(std::string Message = {});

/**
 * @brief 构造图构建失败错误.
 */
[[nodiscard]] TaskError makeGraphBuildError(std::string Message = {});

/**
 * @brief 构造结构化并发作用域失败错误.
 */
[[nodiscard]] TaskError makeScopeFailedError(std::string Message = {});

/**
 * @brief 构造超时错误.
 */
[[nodiscard]] TaskError makeTimeoutError(std::string Message = {});

/**
 * @brief 构造退出请求错误(主循环停止的正常原因).
 */
[[nodiscard]] TaskError makeQuitRequestedError(std::string Message = {});

} // namespace infra

#include <infra/task/impl/TaskErrorImpl.hpp>

namespace infra {

inline std::error_code makeTaskErrorCode(ETaskErrorCode const Code) noexcept {
    return {static_cast<int>(Code), task::getTaskErrorCategory()};
}

inline TaskError makeCancelledError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::Cancelled), std::move(Message)};
}

inline TaskError makeNodeFailedError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::NodeFailed), std::move(Message)};
}

inline TaskError makeGraphBuildError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::GraphBuild), std::move(Message)};
}

inline TaskError makeScopeFailedError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::ScopeFailed), std::move(Message)};
}

inline TaskError makeTimeoutError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::Timeout), std::move(Message)};
}

inline TaskError makeQuitRequestedError(std::string Message) {
    return TaskError{makeTaskErrorCode(ETaskErrorCode::QuitRequested), std::move(Message)};
}

} // namespace infra
