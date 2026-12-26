// SystemInfoPosix.cpp — POSIX(Linux/Android/Apple) 系统信息原语实现.

#include <infra/platform/system/SystemInfo.hpp>

#if !defined(_WIN32)

#    include <cerrno>
#    include <cstdlib>
#    include <fstream>
#    include <iterator>

#    include <sys/syscall.h>
#    include <unistd.h>

#    if defined(__linux__) || defined(__ANDROID__)
#        include <sys/types.h>
#    endif
#    if defined(__APPLE__)
#        include <mach-o/dyld.h>
#        include <pthread.h>
#    endif

namespace infra {
namespace {

// macOS 无 /proc/self/cmdline, 死亡重启命令行以"可执行文件目录 + 基名"合成;
// 基名由构建注入(PICTOR_APP_EXE_NAME, 随 PICTOR_APP_NAME 改名), 未注入回退默认.
#ifndef PICTOR_APP_EXE_NAME
#    define PICTOR_APP_EXE_NAME "pictor"
#endif

std::string dirNameOf(std::string const& Path) {
    size_t const Pos = Path.find_last_of('/');
    if (Pos == std::string::npos) {
        return ".";
    }
    if (Pos == 0) {
        return "/";
    }
    return Path.substr(0, Pos);
}

} // namespace

uint32_t getCurrentProcessId() noexcept {
    return static_cast<uint32_t>(::getpid());
}

uint32_t getCurrentThreadId() noexcept {
#    if defined(__APPLE__)
    uint64_t Tid = 0;
    ::pthread_threadid_np(nullptr, &Tid);
    return static_cast<uint32_t>(Tid);
#    else
    return static_cast<uint32_t>(::syscall(SYS_gettid));
#    endif
}

std::string getExecutableDirectory() {
#    if defined(__APPLE__)
    char Buffer[4096]{};
    uint32_t Size = sizeof(Buffer);
    if (::_NSGetExecutablePath(Buffer, &Size) == 0) {
        return dirNameOf(Buffer);
    }
    return getTempDirectory();
#    else
    char Buffer[4096]{};
    ssize_t const Length = ::readlink("/proc/self/exe", Buffer, sizeof(Buffer) - 1);
    if (Length <= 0) {
        return getTempDirectory();
    }
    return dirNameOf(std::string(Buffer, static_cast<size_t>(Length)));
#    endif
}

std::string getProcessCommandLine() {
#    if defined(__APPLE__)
    return getExecutableDirectory() + "/" PICTOR_APP_EXE_NAME;
#    else
    std::ifstream File("/proc/self/cmdline", std::ios::binary);
    if (!File) {
        return {};
    }
    std::string Content((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    for (char& C : Content) {
        if (C == '\0') {
            C = ' ';
        }
    }
    return Content;
#    endif
}

std::string getTempDirectory() {
    char const* const Temp = std::getenv("TMPDIR");
    return Temp ? Temp : "/tmp";
}

std::string appendExecutableSuffix(std::string const& Name) {
    return Name;
}

} // namespace infra

#endif // !_WIN32
