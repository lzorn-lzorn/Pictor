// ProcessHandlePosix.cpp — POSIX(Linux/Android/Apple) 进程原语实现.
//
//   * 拉起: fork + execv(参数无 shell 介入);
//   * 存活: kill(pid, 0) + 僵尸态探测(退出未收割视为死亡, 见 posixPidIsZombie);
//     终止: kill(pid, SIGKILL);
//   * 退出码: waitpid(WNOHANG) —— 仅亲生子进程(watchdog 重启拉起的实例)
//     可得, 其余返回 nullopt(平台限制, 见头文件);
//   * 命令行重启: 简易空格分词(不支持含空格参数路径);
//   * 崩溃转储: 不支持(Unsupported), 崩溃留存靠文本快照.

#include <infra/platform/process/ProcessHandle.hpp>

#if !defined(_WIN32)

#    include <cerrno>
#    include <cstdio>
#    include <cstring>

#    include <fstream>
#    include <string>

#    include <signal.h>
#    include <sys/wait.h>
#    include <unistd.h>

#    if defined(__APPLE__)
#        include <sys/proc.h>
#        include <sys/sysctl.h>
#    endif

namespace infra {
namespace {

std::string posixError(std::string_view Prefix) {
    return std::string(Prefix) + ": " + std::strerror(errno);
}

// kill(pid, 0) 对"僵尸进程"(已退出、尚未被父进程 waitpid 收割)仍返回成功
// —— 该进程实际已死, 不应计为存活: watchdog 依赖本判定检测游戏进程死亡,
// 父进程未及时收割时僵尸长期滞留会造成"假活"(macOS/Linux 冒烟测试场景 B
// 的失败根因). 经平台进程表读取真实状态:
//   * Apple: sysctl KERN_PROC_PID → kinfo_proc.p_stat == SZOMB;
//   * Linux/Android: /proc/<pid>/stat 的进程状态字段为 'Z'/'X'.
// 平台探测不可用/失败时返回 false, 交由 kill(pid, 0) 探测兜底.
bool posixPidIsZombie(pid_t Pid) noexcept {
#    if defined(__APPLE__)
    int Mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, Pid};
    struct kinfo_proc Info {};
    size_t Size = sizeof(Info);
    if (::sysctl(Mib, 4, &Info, &Size, nullptr, 0) != 0 || Size == 0) {
        return false;
    }
    return Info.kp_proc.p_stat == SZOMB;
#    else
    char Path[64];
    std::snprintf(Path, sizeof(Path), "/proc/%d/stat", static_cast<int>(Pid));
    std::ifstream File(Path);
    std::string Line;
    if (!File || !std::getline(File, Line)) {
        return false;
    }
    // 状态字段是 "(comm)" 之后的第一个字符(comm 可含空格/括号, 从右找 ')').
    const size_t Paren = Line.rfind(')');
    if (Paren == std::string::npos || Paren + 2 >= Line.size()) {
        return false;
    }
    const char State = Line[Paren + 2];
    return State == 'Z' || State == 'X';
#    endif
}

} // namespace

std::optional<ProcessHandle> spawnProcess(std::string const& ExePath,
                                          std::vector<std::string> const& Args,
                                          PlatformError& OutError) {
    pid_t const Pid = ::fork();
    if (Pid == 0) {
        std::vector<char*> Argv;
        Argv.push_back(const_cast<char*>(ExePath.c_str()));
        for (std::string const& Arg : Args) {
            Argv.push_back(const_cast<char*>(Arg.c_str()));
        }
        Argv.push_back(nullptr);
        ::execv(ExePath.c_str(), Argv.data());
        ::_exit(127);
    }
    if (Pid < 0) {
        OutError = {EStatus::Error, posixError("fork 失败")};
        return std::nullopt;
    }
    return ProcessHandle(static_cast<uint64_t>(Pid));
}

std::optional<ProcessHandle> spawnProcessCommandLine(std::string const& RawCommandLine,
                                                     PlatformError& OutError) {
    std::vector<std::string> Tokens;
    size_t Start = 0;
    while (Start <= RawCommandLine.size()) {
        while (Start < RawCommandLine.size() && RawCommandLine[Start] == ' ') {
            ++Start;
        }
        if (Start >= RawCommandLine.size()) {
            break;
        }
        size_t const End = RawCommandLine.find(' ', Start);
        Tokens.push_back(RawCommandLine.substr(
            Start, End == std::string::npos ? std::string::npos : End - Start));
        if (End == std::string::npos) {
            break;
        }
        Start = End + 1;
    }
    if (Tokens.empty()) {
        OutError = {EStatus::InvalidArgument, "重启命令行为空"};
        return std::nullopt;
    }
    std::string const Exe = Tokens.front();
    Tokens.erase(Tokens.begin());
    return spawnProcess(Exe, Tokens, OutError);
}

std::optional<ProcessHandle> openProcess(uint32_t Pid, PlatformError& OutError) {
    (void)OutError;
    return ProcessHandle(Pid);
}

bool isProcessAlive(ProcessHandle const& Process) noexcept {
    if (!Process.valid()) {
        return false;
    }
    const pid_t Pid = static_cast<pid_t>(Process.Handle);
    if (posixPidIsZombie(Pid)) {
        return false;   // 已退出未收割(僵尸): 视为死亡
    }
    return ::kill(Pid, 0) == 0;
}

std::optional<int32_t> getProcessExitCode(ProcessHandle const& Process) noexcept {
    if (!Process.valid()) {
        return std::nullopt;
    }
    int Status = 0;
    pid_t const Result = ::waitpid(static_cast<pid_t>(Process.Handle), &Status, WNOHANG);
    if (Result <= 0) {
        return std::nullopt;
    }
    if (WIFEXITED(Status)) {
        return WEXITSTATUS(Status);
    }
    if (WIFSIGNALED(Status)) {
        return 128 + WTERMSIG(Status);
    }
    return std::nullopt;
}

void closeProcessHandle(ProcessHandle& Process) noexcept {
    Process = {};
}

bool terminateProcess(ProcessHandle const& Process) noexcept {
    return Process.valid() && ::kill(static_cast<pid_t>(Process.Handle), SIGKILL) == 0;
}

bool isPidAlive(uint32_t Pid) noexcept {
    if (Pid == 0) {
        return false;
    }
    if (posixPidIsZombie(static_cast<pid_t>(Pid))) {
        return false;   // 已退出未收割(僵尸): 视为死亡
    }
    return ::kill(static_cast<pid_t>(Pid), 0) == 0 || errno == EPERM;
}

bool writeProcessMinidump(uint32_t Pid, std::string const& DumpPath, PlatformError& OutError) {
    (void)Pid;
    (void)DumpPath;
    OutError = {EStatus::Unsupported, "POSIX 平台不支持 minidump(仅文本快照)"};
    return false;
}

} // namespace infra

#endif // !_WIN32
