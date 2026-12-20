// ProcessHandleWin32.cpp — Windows 进程原语实现.
//
//   * 拉起: CreateProcessW(命令行由 quoteCommandLineArg 组装 / 原始命令行直通);
//   * 存活: WaitForSingleObject(0); 退出码: GetExitCodeProcess;
//   * 终止: TerminateProcess; 探测: OpenProcess(SYNCHRONIZE) 瞬时句柄;
//   * 崩溃转储: 动态加载 dbghelp.dll 的 MiniDumpWriteDump(全量内存) ——
//     不引入静态链接依赖, 缺失时降级为文本快照(由调用方决定).

#include <infra/platform/process/ProcessHandle.hpp>

#if defined(_WIN32)

#    include <infra/platform/detail/Win32Utils.hpp>

#    include <dbghelp.h>

namespace infra {

std::optional<ProcessHandle> spawnProcess(std::string const& ExePath,
                                          std::vector<std::string> const& Args,
                                          PlatformError& OutError) {
    using infra::detail::quoteCommandLineArg;
    using infra::detail::utf8ToWide;
    using infra::detail::win32Error;

    std::string CommandLine = quoteCommandLineArg(ExePath);
    for (std::string const& Arg : Args) {
        CommandLine += ' ';
        CommandLine += quoteCommandLineArg(Arg);
    }
    STARTUPINFOW Startup{};
    Startup.cb = sizeof(Startup);
    PROCESS_INFORMATION Info{};
    std::wstring Wide = utf8ToWide(CommandLine);   // 非 const: CreateProcessW 可能改写缓冲区
    if (!::CreateProcessW(nullptr, Wide.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                          &Startup, &Info)) {
        OutError = {EStatus::Error, win32Error("创建进程失败: " + CommandLine)};
        return std::nullopt;
    }
    ::CloseHandle(Info.hThread);
    return ProcessHandle(reinterpret_cast<uint64_t>(Info.hProcess));
}

std::optional<ProcessHandle> spawnProcessCommandLine(std::string const& RawCommandLine,
                                                     PlatformError& OutError) {
    STARTUPINFOW Startup{};
    Startup.cb = sizeof(Startup);
    PROCESS_INFORMATION Info{};
    std::wstring Wide = infra::detail::utf8ToWide(RawCommandLine);
    if (!::CreateProcessW(nullptr, Wide.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                          &Startup, &Info)) {
        OutError = {EStatus::Error,
                    infra::detail::win32Error("创建进程失败: " + RawCommandLine)};
        return std::nullopt;
    }
    ::CloseHandle(Info.hThread);
    return ProcessHandle(reinterpret_cast<uint64_t>(Info.hProcess));
}

std::optional<ProcessHandle> openProcess(uint32_t Pid, PlatformError& OutError) {
    HANDLE const Process = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION |
                                             PROCESS_TERMINATE,
                                         FALSE, Pid);
    if (!Process) {
        OutError = {EStatus::Error, infra::detail::win32Error("OpenProcess 失败")};
        return std::nullopt;
    }
    return ProcessHandle(reinterpret_cast<uint64_t>(Process));
}

bool isProcessAlive(ProcessHandle const& Process) noexcept {
    return Process.valid() &&
           ::WaitForSingleObject(reinterpret_cast<HANDLE>(Process.Handle), 0) == WAIT_TIMEOUT;
}

std::optional<int32_t> getProcessExitCode(ProcessHandle const& Process) noexcept {
    if (!Process.valid()) {
        return std::nullopt;
    }
    DWORD Code = 0;
    if (!::GetExitCodeProcess(reinterpret_cast<HANDLE>(Process.Handle), &Code)) {
        return std::nullopt;
    }
    return static_cast<int32_t>(Code);
}

void closeProcessHandle(ProcessHandle& Process) noexcept {
    if (Process.valid()) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Process.Handle));
    }
    Process = {};
}

bool terminateProcess(ProcessHandle const& Process) noexcept {
    return Process.valid() && ::TerminateProcess(reinterpret_cast<HANDLE>(Process.Handle), 1);
}

bool isPidAlive(uint32_t Pid) noexcept {
    if (Pid == 0) {
        return false;
    }
    HANDLE const Process = ::OpenProcess(SYNCHRONIZE, FALSE, Pid);
    if (!Process) {
        return false;
    }
    bool const Alive = ::WaitForSingleObject(Process, 0) == WAIT_TIMEOUT;
    ::CloseHandle(Process);
    return Alive;
}

bool writeProcessMinidump(uint32_t Pid, std::string const& DumpPath, PlatformError& OutError) {
    using infra::detail::utf8ToWide;
    using infra::detail::win32Error;

    HMODULE const DbgHelp = ::LoadLibraryW(L"dbghelp.dll");
    if (!DbgHelp) {
        OutError = {EStatus::Error, win32Error("加载 dbghelp.dll 失败")};
        return false;
    }
    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                              PMINIDUMP_EXCEPTION_INFORMATION,
                                              PMINIDUMP_USER_STREAM_INFORMATION,
                                              PMINIDUMP_CALLBACK_INFORMATION);
    auto const WriteDump = reinterpret_cast<MiniDumpWriteDumpFn>(
        ::GetProcAddress(DbgHelp, "MiniDumpWriteDump"));
    if (!WriteDump) {
        ::FreeLibrary(DbgHelp);
        OutError = {EStatus::Unsupported, "dbghelp.dll 缺少 MiniDumpWriteDump"};
        return false;
    }
    HANDLE const Process = ::OpenProcess(PROCESS_ALL_ACCESS, FALSE, Pid);
    if (!Process) {
        ::FreeLibrary(DbgHelp);
        OutError = {EStatus::Error, win32Error("打开游戏进程失败(无法写转储)")};
        return false;
    }
    HANDLE const File = ::CreateFileW(utf8ToWide(DumpPath).c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        ::CloseHandle(Process);
        ::FreeLibrary(DbgHelp);
        OutError = {EStatus::Error, win32Error("转储文件创建失败")};
        return false;
    }
    MINIDUMP_TYPE const Type = static_cast<MINIDUMP_TYPE>(
        MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithThreadInfo |
        MiniDumpWithUnloadedModules);
    BOOL const Ok = WriteDump(Process, Pid, File, Type, nullptr, nullptr, nullptr);
    if (!Ok) {
        OutError = {EStatus::Error, win32Error("MiniDumpWriteDump 失败")};
    }
    ::CloseHandle(File);
    ::CloseHandle(Process);
    ::FreeLibrary(DbgHelp);
    return Ok == TRUE;
}

} // namespace infra

#endif // _WIN32
