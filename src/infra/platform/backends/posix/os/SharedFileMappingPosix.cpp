// SharedFileMappingPosix.cpp — POSIX(Linux/Android/Apple) 文件映射实现.
//
//   * 文件: open(O_RDWR | O_CREAT, 0644) + ftruncate(Size);
//   * 映射: mmap(MAP_SHARED, PROT_READ | PROT_WRITE);
//   * 两侧按同一路径各自打开 → 映射同一物理页, 原子操作跨进程可见.

#include <infra/platform/ipc/SharedFileMapping.hpp>

#if !defined(_WIN32)

#    include <cerrno>
#    include <cstring>

#    include <fcntl.h>
#    include <sys/mman.h>
#    include <sys/stat.h>
#    include <unistd.h>

namespace infra {
namespace {

std::string posixError(std::string_view Prefix) {
    return std::string(Prefix) + ": " + std::strerror(errno);
}

} // namespace

std::optional<SharedFileMapping> createSharedFileMapping(std::string const& Path, size_t Size,
                                                         PlatformError& OutError) {
    int const Fd = ::open(Path.c_str(), O_RDWR | O_CREAT, 0644);
    if (Fd < 0) {
        OutError = {EStatus::Error, posixError("IPC 文件创建失败")};
        return std::nullopt;
    }
    if (::ftruncate(Fd, static_cast<off_t>(Size)) != 0) {
        OutError = {EStatus::Error, posixError("IPC 文件尺寸设置失败")};
        ::close(Fd);
        return std::nullopt;
    }
    void* const Base = ::mmap(nullptr, Size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) {
        OutError = {EStatus::Error, posixError("mmap 失败")};
        ::close(Fd);
        return std::nullopt;
    }
    return SharedFileMapping(Base, Size, static_cast<uint64_t>(Fd), 0);
}

std::optional<SharedFileMapping> openSharedFileMapping(std::string const& Path, size_t MinSize,
                                                       PlatformError& OutError) {
    int const Fd = ::open(Path.c_str(), O_RDWR);
    if (Fd < 0) {
        OutError = {EStatus::Error, posixError("IPC 文件打开失败")};
        return std::nullopt;
    }
    struct stat Status {};
    if (::fstat(Fd, &Status) != 0 || static_cast<size_t>(Status.st_size) < MinSize) {
        ::close(Fd);
        OutError = {EStatus::InvalidArgument, "IPC 文件尺寸不足(可能为旧版本残留)"};
        return std::nullopt;
    }
    void* const Base = ::mmap(nullptr, MinSize, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) {
        OutError = {EStatus::Error, posixError("mmap 失败")};
        ::close(Fd);
        return std::nullopt;
    }
    return SharedFileMapping(Base, MinSize, static_cast<uint64_t>(Fd), 0);
}

void closeSharedFileMapping(SharedFileMapping& Mapping) noexcept {
    if (Mapping.Base) {
        ::munmap(Mapping.Base, Mapping.Size);
    }
    if (Mapping.Handle0) {
        ::close(static_cast<int>(Mapping.Handle0));
    }
    Mapping = {};
}

} // namespace infra

#endif // !_WIN32
