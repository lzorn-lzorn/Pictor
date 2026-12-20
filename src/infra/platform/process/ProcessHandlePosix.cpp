// ProcessHandlePosix.cpp — POSIX(Linux/Android/Apple) 进程原语实现.
//
//   * 拉起: fork + execv(参数无 shell 介入);
//   * 存活: kill(pid, 0); 终止: kill(pid, SIGKILL);
//   * 退出码: waitpid(WNOHANG) —— 仅亲生子进程(watchdog 重启拉起的实例)
//     可得, 其余返回 nullopt(平台限制, 见头文件);
//   * 命令行重启: 简易空格分词(不支持含空格参数路径);
//   * 崩溃转储: 不支持(Unsupported), 崩溃留存靠文本快照.

#include <infra/platform/process/ProcessHandle.hpp>

#if !defined(_WIN32)

#    include <cerrno>
#    include <cstring>

#    include <signal.h>
#    include <sys/wait.h>
#    include <unistd.h>

namespace infra {
namespace {

std::string posixError(std::string_view Prefix) {
    return std::string(Prefix) + ": " + std::strerror(errno);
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
    return Process.valid() && ::kill(static_cast<pid_t>(Process.Handle), 0) == 0;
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
