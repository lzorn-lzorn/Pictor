#pragma once
// ============================================================================
// AssetError.hpp — 运行时资产操作统一错误值(infra/asset 模块)
// ============================================================================
//
// [职责]
//   资产管理器(AssetManager)运行期操作的错误模型: 创建/查询/变更/删除/
//   持久化。与导入管线的 ImportError(构建期)分层, 与信封层的历史
//   string 错误(Asset::finishLoad/pack/unpack)各自闭环 —— 管理器把信封
//   层错误包装进 Message。
//
// [线程契约] 纯数据值类型。

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace infra::asset {

/** @brief 错误码(稳定取值, 用于聚合统计与回退决策)。 */
enum class EAssetErrorCode : uint8_t {
    None = 0,
    NotFound,         // 查询目标不存在(Url/GId/句柄已失效)
    AlreadyExists,    // 创建目标 Url 已被占用
    StillReferenced,  // 删除被依赖方拒绝(FailIfReferenced 策略)
    InvalidState,     // 资产处于不允许该操作的状态(如未加载即打包)
    NoCodec,          // 类别无注册编解码器
    CodecFailed,      // 编解码执行失败(原因入 Message)
    IoFailed,         // 文件读写失败
    Cancelled,        // 异步加载被取消
    InvalidArgument,  // 参数非法(空 Url/空路径等)
};

struct AssetError {
    EAssetErrorCode Code{EAssetErrorCode::None};
    std::string Message;

    [[nodiscard]] bool isOk() const noexcept { return Code == EAssetErrorCode::None; }
    [[nodiscard]] explicit operator bool() const noexcept { return !isOk(); }
};

// 构造约定: 直接聚合初始化(优先 C++20 指定初始化), 例如
//   AssetError{ .Code = EAssetErrorCode::NotFound, .Message = std::move(Message) }

/** @brief 错误码诊断文本(未知取值返回 "unknown")。 */
[[nodiscard]] constexpr std::string_view assetErrorCodeName(EAssetErrorCode Code) noexcept
{
    using namespace std::string_view_literals;
    switch (Code) {
    case EAssetErrorCode::None:            return "none"sv;
    case EAssetErrorCode::NotFound:        return "notFound"sv;
    case EAssetErrorCode::AlreadyExists:   return "alreadyExists"sv;
    case EAssetErrorCode::StillReferenced: return "stillReferenced"sv;
    case EAssetErrorCode::InvalidState:    return "invalidState"sv;
    case EAssetErrorCode::NoCodec:         return "noCodec"sv;
    case EAssetErrorCode::CodecFailed:     return "codecFailed"sv;
    case EAssetErrorCode::IoFailed:        return "ioFailed"sv;
    case EAssetErrorCode::Cancelled:       return "cancelled"sv;
    case EAssetErrorCode::InvalidArgument: return "invalidArgument"sv;
    default:                               return "unknown"sv;
    }
}

} // namespace infra::asset
