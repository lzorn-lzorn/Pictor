// Win32Utils.hpp — Win32 平台实现文件的共享工具(私有头, 不出公共头).
//
// 仅被 PlatformOs 的 Win32 实现 include: UTF-8/UTF-16 互转、win32 错误文本、
// CreateProcess 命令行参数引号规则. 命名空间 infra::detail —— 与模块外
// 命名空间隔离, 防止符号冲突.

#pragma once

#if defined(_WIN32)

#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>

#    include <string>
#    include <string_view>

namespace infra::detail {

/**
 * @brief UTF-16 → UTF-8.
 */
[[nodiscard]] std::string wideToUtf8(std::wstring_view Wide);

/**
 * @brief UTF-8 → UTF-16.
 */
[[nodiscard]] std::wstring utf8ToWide(std::string_view Utf8);

/**
 * @brief 当前 GetLastError 的可读文本(含错误码).
 */
[[nodiscard]] std::string win32Error(std::string_view Prefix);

/**
 * @brief CreateProcess 命令行参数引号规则: 含空格/制表/引号则加引号并翻倍内部引号.
 */
[[nodiscard]] std::string quoteCommandLineArg(std::string const& Arg);

} // namespace infra::detail

#endif // _WIN32
