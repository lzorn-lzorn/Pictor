// GenericPlatform.hpp — platform 模块对外的统一公共头.
//
// 定位: 外部获取各种平台信息的唯一入口 —— 只 include 本头即可获得:
//   * 编译期平台身份: EPlatformKind / GCurrentPlatform / GIsXxx / GPlatformName;
//   * 平台公共词汇与接口: 句柄/能力/事件、六子模块接口(窗口/显示器/事件源/
//     呈现面/服务/字体)、GenericApplication 门面;
//   * 平台时间原语: getMonotonicMicroseconds 等(无状态, 无需初始化即可用).
//
// 运行期能力查询经 GenericApplication::getCapabilities(): 编译期身份与
// 运行期能力互补 —— 前者回答"构建目标是什么平台", 后者回答"当前环境
// 能做什么"(如同一二进制既可跑在有窗口桌面、也可跑在 headless CI).
//
// 内部模块头仍可按需精确包含; 本头面向外部消费者与引擎统一入口
// (infra/Infra.hpp 的 platform 段即引用本头).

#pragma once

#if defined(__APPLE__)
#    include <TargetConditionals.h>  // TARGET_OS_IPHONE(macOS/iOS 区分)
#endif

// ---- 平台公共词汇与事件 ----
#include <infra/platform/PlatformTypes.hpp>
#include <infra/platform/PlatformEvent.hpp>
#include <infra/platform/PlatformEventBus.hpp>  // 事件总线接入(类型化输入事件 + 转投桥)

// ---- 六子模块接口 ----
#include <infra/platform/IWindowManager.hpp>
#include <infra/platform/IGenericWindow.hpp>
#include <infra/platform/IExternalViewEmbedder.hpp>
#include <infra/platform/IMonitorManager.hpp>
#include <infra/platform/IEventSource.hpp>
#include <infra/platform/ISurfaceManager.hpp>
#include <infra/platform/IServices.hpp>
#include <infra/platform/font/IFontManager.hpp>

// ---- 后端契约与门面 ----
#include <infra/platform/IApplicationBackend.hpp>
#include <infra/platform/IGenericApplication.hpp>
#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/backends/Backends.hpp>

// ---- 时间原语 ----
#include <infra/platform/time/Time.hpp>

namespace infra {

// ============================ 编译期平台身份 ===============================

/**
 * @brief 编译期平台种类(构建目标).
 * @note 与运行期 AppCapabilities 互补: 本枚举回答"构建目标", 能力标志回答
 *       "当前环境能做什么".
 */
enum class EPlatformKind : uint8_t {
    Windows,
    MacOS,
    Linux,
    Android,
    IOS,
    Unknown,
};

// ---- 当前构建目标(编译期常量) ----
#if defined(_WIN32)
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::Windows;
#elif defined(__APPLE__)
#    if TARGET_OS_IPHONE
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::IOS;
#    else
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::MacOS;
#    endif
#elif defined(__ANDROID__)
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::Android;
#elif defined(__linux__)
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::Linux;
#else
inline constexpr EPlatformKind GCurrentPlatform = EPlatformKind::Unknown;
#endif

// ---- 逐平台谓词(便于 if constexpr 分支) ----
inline constexpr bool GIsWindows = GCurrentPlatform == EPlatformKind::Windows;
inline constexpr bool GIsMacOS   = GCurrentPlatform == EPlatformKind::MacOS;
inline constexpr bool GIsLinux   = GCurrentPlatform == EPlatformKind::Linux;
inline constexpr bool GIsAndroid = GCurrentPlatform == EPlatformKind::Android;
inline constexpr bool GIsIOS     = GCurrentPlatform == EPlatformKind::IOS;

// ---- 平台名(日志/诊断用, UTF-8) ----
inline constexpr char const *GPlatformName = [] {
    switch (GCurrentPlatform) {
        case EPlatformKind::Windows: return "Windows";
        case EPlatformKind::MacOS:   return "macOS";
        case EPlatformKind::Linux:   return "Linux";
        case EPlatformKind::Android: return "Android";
        case EPlatformKind::IOS:     return "iOS";
        case EPlatformKind::Unknown: return "Unknown";
    }
    return "Unknown";
}();

} // namespace infra
