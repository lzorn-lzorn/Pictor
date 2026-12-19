#pragma once
// ============================================================================
// ImportError.hpp — 导入管线的统一错误值类型(infra/asset 模块)
// ============================================================================
//
// [错误模型]
//   管线全程使用 std::expected<T, ImportError>; 异常只留给内存分配失败等
//   不可恢复条件。ImportError 携带(阶段, 错误码, 消息)三级定位; 可恢复的
//   告警不进入 Error, 走 ImportResult::Diagnostics(翻译器/步骤的共享容器)。
//
// [与 Asset 既有错误的关系]
//   Asset 信封层(finishLoad/pack/unpack)沿用 std::expected<T, std::string>
//   (历史契约); 管线层把其错误包装进 ImportError::Message, 阶段标
//   Translate/Build, 两层各自闭环, 不在信封层引入本类型。

#include <infra/common/Export.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace infra::asset {

/** @brief 导入失败原因分类(错误码稳定, 用于聚合统计与回退决策)。 */
enum class EImportErrorCode : uint32_t {
    None = 0,          // 成功(ImportResult::Error 的缺省值)
    NoTranslator,      // 无翻译器认领该源(格式未接入)
    Cancelled,         // 协作取消(stop_token 检查点触发)
    InvalidInput,      // 输入非法(文件不可读、字节损坏、编码错误)
    LimitExceeded,     // 超出资源上限(见 ResourceLimits.hpp)
    TranslateFailed,   // 翻译器解析/校验失败(格式层)
    StepFailed,        // 管线步骤失败(策略层)
    CacheIoFailed,     // 产物缓存读写失败
    DatabaseIoFailed,  // 资产数据库读写失败
    Unsupported,       // 已识别但不受支持的特性(如压缩负载 v1)
};

/** @brief 导入流水线阶段(错误与结果定位用)。 */
enum class EImportStage : uint8_t {
    None = 0,      // 无阶段(输入校验等入口错误)
    Probe,         // 翻译器探测/选择
    Translate,     // 格式翻译(源字节 → Asset)
    Pipeline,      // 策略步骤执行
    Build,         // 打包/封装
    Commit,        // 缓存/数据库落盘
};

struct ImportError {
    EImportErrorCode Code{EImportErrorCode::None};
    EImportStage Stage{EImportStage::None};
    std::string Message;

    [[nodiscard]] bool isOk() const noexcept { return Code == EImportErrorCode::None; }
    [[nodiscard]] explicit operator bool() const noexcept { return !isOk(); }
};

[[nodiscard]] inline ImportError makeImportError(EImportErrorCode Code, EImportStage Stage,
                                                 std::string Message)
{
    return ImportError{Code, Stage, std::move(Message)};
}

/** @brief 错误码的诊断文本(日志/测试用; 未知取值返回 "unknown")。 */
[[nodiscard]] PICTOR_CORE_API std::string_view importErrorCodeName(EImportErrorCode Code) noexcept;

/** @brief 阶段名的诊断文本(未知取值返回 "unknown")。 */
[[nodiscard]] PICTOR_CORE_API std::string_view importStageName(EImportStage Stage) noexcept;

} // namespace infra::asset
