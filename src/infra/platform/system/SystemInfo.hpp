// SystemInfo.hpp — 系统信息原语: 进程/线程 id、可执行文件目录、命令行、临时目录.
//
// 定位: watchdog 客户端默认路径推导(IPC 文件 / 共享日志 / watchdog 可执行
// 文件放可执行文件旁)与死亡重启命令行捕获. 属 PlatformOs 叶子目标 —— 引擎
// 与 watchdog 独立进程共用同一实现.

#pragma once

#include <cstdint>
#include <string>

namespace infra {

/**
 * @brief 当前进程 id.
 */
[[nodiscard]] uint32_t getCurrentProcessId() noexcept;

/**
 * @brief 当前线程 id(跨平台一致的诊断标识, 非 OS 原始 id).
 */
[[nodiscard]] uint32_t getCurrentThreadId() noexcept;

/**
 * @brief 当前可执行文件所在目录(不带尾部分隔符; 失败回退临时目录).
 */
[[nodiscard]] std::string getExecutableDirectory();

/**
 * @brief 当前进程原始命令行(含可执行文件路径; 供死亡后原样重启).
 */
[[nodiscard]] std::string getProcessCommandLine();

/**
 * @brief 系统临时目录(不带尾部分隔符).
 */
[[nodiscard]] std::string getTempDirectory();

/**
 * @brief 按平台习惯补可执行文件后缀("PictorWatchdog" → "PictorWatchdog.exe").
 */
[[nodiscard]] std::string appendExecutableSuffix(std::string const& Name);

} // namespace infra
