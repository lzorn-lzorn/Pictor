// LocalWallTime.hpp — watchdog 日志的本地墙钟文本(头文件实现).
//
// C++20 tzdb(std::chrono::current_zone / zoned_time)并非所有标准库都提供:
//   * MSVC 与 libstdc++(GCC 13+): 完整支持(特性宏 __cpp_lib_chrono >= 201907L);
//   * Apple libc++: __config_site 中 _LIBCPP_HAS_TIME_ZONE_DATABASE = 0,
//     tzdb 一族 API 整体不可用(直接使用会在 macOS 上编译失败).
// 两条路径产出逐字符一致的文本, 仅换算方式不同; 平台选择完全由标准库
// 特性宏决定, 不涉及任何平台宏, 因此其余平台行为与原先一致.

#pragma once

#include <chrono>
#include <ctime>
#include <format>
#include <string>
#include <version>

namespace pictor::watchdog {

#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L

/**
 * @brief 本地日期时间 "YYYY-MM-DD HH:MM:SS"(tzdb 路径: zoned_time + current_zone).
 */
inline std::string localDateTimeString(std::chrono::system_clock::time_point Now) {
    using namespace std::chrono;
    auto const Local = zoned_time(current_zone(), time_point_cast<seconds>(Now));
    return std::format("{:%Y-%m-%d %H:%M:%S}", Local);
}

/**
 * @brief 本地文件戳 "YYYYMMDD_HHMMSS"(tzdb 路径: zoned_time + current_zone).
 */
inline std::string localFileStampString(std::chrono::system_clock::time_point Now) {
    using namespace std::chrono;
    auto const Local = zoned_time(current_zone(), time_point_cast<seconds>(Now));
    return std::format("{:%Y%m%d_%H%M%S}", Local);
}

#else // 无 tzdb 标准库(Apple libc++ 等): C 库 localtime 换算本地时间.

namespace detail {

inline void breakdownLocalTime(std::time_t T, std::tm& OutTm) {
#if defined(_WIN32)
    localtime_s(&OutTm, &T);
#else
    localtime_r(&T, &OutTm);
#endif
}

} // namespace detail

/**
 * @brief 本地日期时间 "YYYY-MM-DD HH:MM:SS"(无 tzdb 路径: strftime)。
 */
inline std::string localDateTimeString(std::chrono::system_clock::time_point Now) {
    std::tm Tm{};
    detail::breakdownLocalTime(std::chrono::system_clock::to_time_t(Now), Tm);
    char Buf[32];
    std::strftime(Buf, sizeof(Buf), "%Y-%m-%d %H:%M:%S", &Tm);
    return Buf;
}

/**
 * @brief 本地文件戳 "YYYYMMDD_HHMMSS"(无 tzdb 路径: strftime)。
 */
inline std::string localFileStampString(std::chrono::system_clock::time_point Now) {
    std::tm Tm{};
    detail::breakdownLocalTime(std::chrono::system_clock::to_time_t(Now), Tm);
    char Buf[32];
    std::strftime(Buf, sizeof(Buf), "%Y%m%d_%H%M%S", &Tm);
    return Buf;
}

#endif

} // namespace pictor::watchdog
