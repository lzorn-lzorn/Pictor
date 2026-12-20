// ProcessHandle.hpp — 进程原语: 拉起 / 打开 / 存活探测 / 退出码 / 终止 / 转储.
//
// 定位: watchdog 拉起与监视游戏进程、死亡后终止卡死进程与写崩溃转储的全套
// 进程级原语. 属 PlatformOs 叶子目标 —— 引擎与 watchdog 独立进程共用同一
// 实现, 不链接 Infra / SDL.
//
// 平台差异:
//   * 存活探测: Win32 WaitForSingleObject(0); POSIX kill(pid, 0);
//   * 退出码: Win32 GetExitCodeProcess(任意进程); POSIX 仅亲生子进程可得
//     (watchdog 重启拉起的实例), 其余返回 nullopt;
//   * 崩溃转储: Win32 动态加载 dbghelp 写全量 minidump; 其余平台
//     Unsupported;
//   * 命令行重启: Win32 原始命令行直通 CreateProcessW; POSIX 简易空格分词
//     (不支持含空格参数路径, 复杂情形请用脚本包装).

#pragma once

#include <infra/platform/PlatformTypes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace infra {

/**
 * @brief 进程句柄(值语义, 可移动不可复制).
 */
struct ProcessHandle {
    uint64_t Handle{0};   ///< Win32 HANDLE / POSIX pid; 0 = 无效

    ProcessHandle() = default;

    explicit ProcessHandle(uint64_t InHandle) : Handle(InHandle) {}

    ProcessHandle(ProcessHandle const&) = delete;
    ProcessHandle& operator=(ProcessHandle const&) = delete;

    ProcessHandle(ProcessHandle&& Other) noexcept {
        *this = std::move(Other);
    }

    ProcessHandle& operator=(ProcessHandle&& Other) noexcept {
        if (this != &Other) {
            Handle = Other.Handle;
            Other.Handle = 0;
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return Handle != 0; }
};

/**
 * @brief 按可执行文件路径 + 参数列表拉起新进程(参数无 shell 介入, 自动引号).
 * @param ExePath 可执行文件路径
 * @param Args 参数列表(不含 argv[0])
 * @param OutError 失败时写入结构化错误
 * @return 进程句柄; 失败返回 nullopt
 */
[[nodiscard]] std::optional<ProcessHandle> spawnProcess(std::string const& ExePath,
                                                        std::vector<std::string> const& Args,
                                                        PlatformError& OutError);

/**
 * @brief 按原始命令行拉起新进程(崩溃后原样重启游戏用).
 * @param RawCommandLine 完整命令行(含可执行文件路径, 与 GetCommandLine 同构)
 * @param OutError 失败时写入结构化错误
 * @return 进程句柄; 失败返回 nullopt
 * @note POSIX 按空格简易分词; Win32 原样直通
 */
[[nodiscard]] std::optional<ProcessHandle> spawnProcessCommandLine(
    std::string const& RawCommandLine, PlatformError& OutError);

/**
 * @brief 打开已存在进程的句柄(按 pid).
 * @param Pid 目标进程 id
 * @param OutError 失败时写入结构化错误
 * @return 进程句柄; 失败返回 nullopt
 */
[[nodiscard]] std::optional<ProcessHandle> openProcess(uint32_t Pid, PlatformError& OutError);

/**
 * @brief 进程是否仍在运行.
 */
[[nodiscard]] bool isProcessAlive(ProcessHandle const& Process) noexcept;

/**
 * @brief 取进程退出码(仅进程已退出时; 平台不支持返回 nullopt).
 */
[[nodiscard]] std::optional<int32_t> getProcessExitCode(ProcessHandle const& Process) noexcept;

/**
 * @brief 关闭进程句柄(幂等; POSIX 为无操作).
 */
void closeProcessHandle(ProcessHandle& Process) noexcept;

/**
 * @brief 强制终止进程(不等待收尾).
 * @return 是否已发出终止
 */
[[nodiscard]] bool terminateProcess(ProcessHandle const& Process) noexcept;

/**
 * @brief 按 pid 探测进程存活(无句柄场景, 如接管判定).
 */
[[nodiscard]] bool isPidAlive(uint32_t Pid) noexcept;

/**
 * @brief 写进程崩溃转储.
 * @param Pid 目标进程 id(必须仍存活)
 * @param DumpPath 输出文件路径(通常 .dmp)
 * @param OutError 失败时写入结构化错误
 * @return 是否成功; Win32 写全量 minidump(动态加载 dbghelp), 其余平台失败
 */
[[nodiscard]] bool writeProcessMinidump(uint32_t Pid, std::string const& DumpPath,
                                        PlatformError& OutError);

} // namespace infra
