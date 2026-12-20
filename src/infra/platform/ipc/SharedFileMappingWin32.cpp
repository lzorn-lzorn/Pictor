// SharedFileMappingWin32.cpp — Windows 文件映射实现.
//
//   * 文件: CreateFileW(OPEN_ALWAYS / OPEN_EXISTING, 读写共享);
//   * 映射: CreateFileMappingW + MapViewOfFile(FILE_MAP_ALL_ACCESS);
//   * 两侧按同一路径各自打开 → 映射同一物理页, 原子操作跨进程可见.

#include <infra/platform/ipc/SharedFileMapping.hpp>

#if defined(_WIN32)

#    include <infra/platform/detail/Win32Utils.hpp>

namespace infra {

std::optional<SharedFileMapping> createSharedFileMapping(std::string const& Path, size_t Size,
                                                         PlatformError& OutError) {
    using infra::detail::utf8ToWide;
    using infra::detail::win32Error;

    HANDLE const File = ::CreateFileW(utf8ToWide(Path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        OutError = {EStatus::Error, win32Error("IPC 文件创建失败")};
        return std::nullopt;
    }
    LARGE_INTEGER FileSize{};
    FileSize.QuadPart = static_cast<LONGLONG>(Size);
    ::SetFilePointerEx(File, FileSize, nullptr, FILE_BEGIN);
    ::SetEndOfFile(File);
    HANDLE const Mapping = ::CreateFileMappingW(File, nullptr, PAGE_READWRITE, 0,
                                                static_cast<DWORD>(Size), nullptr);
    if (!Mapping) {
        OutError = {EStatus::Error, win32Error("映射对象创建失败")};
        ::CloseHandle(File);
        return std::nullopt;
    }
    void* const Base = ::MapViewOfFile(Mapping, FILE_MAP_ALL_ACCESS, 0, 0, Size);
    if (!Base) {
        OutError = {EStatus::Error, win32Error("映射视图创建失败")};
        ::CloseHandle(Mapping);
        ::CloseHandle(File);
        return std::nullopt;
    }
    return SharedFileMapping{Base, Size, reinterpret_cast<uint64_t>(Mapping),
                             reinterpret_cast<uint64_t>(File)};
}

std::optional<SharedFileMapping> openSharedFileMapping(std::string const& Path, size_t MinSize,
                                                       PlatformError& OutError) {
    using infra::detail::utf8ToWide;
    using infra::detail::win32Error;

    HANDLE const File = ::CreateFileW(utf8ToWide(Path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        OutError = {EStatus::Error, win32Error("IPC 文件打开失败")};
        return std::nullopt;
    }
    LARGE_INTEGER FileSize{};
    ::GetFileSizeEx(File, &FileSize);
    if (FileSize.QuadPart < static_cast<LONGLONG>(MinSize)) {
        ::CloseHandle(File);
        OutError = {EStatus::InvalidArgument, "IPC 文件尺寸不足(可能为旧版本残留)"};
        return std::nullopt;
    }
    HANDLE const Mapping = ::CreateFileMappingW(File, nullptr, PAGE_READWRITE, 0,
                                                static_cast<DWORD>(MinSize), nullptr);
    if (!Mapping) {
        OutError = {EStatus::Error, win32Error("映射对象创建失败")};
        ::CloseHandle(File);
        return std::nullopt;
    }
    void* const Base = ::MapViewOfFile(Mapping, FILE_MAP_ALL_ACCESS, 0, 0, MinSize);
    if (!Base) {
        OutError = {EStatus::Error, win32Error("映射视图创建失败")};
        ::CloseHandle(Mapping);
        ::CloseHandle(File);
        return std::nullopt;
    }
    return SharedFileMapping{Base, MinSize, reinterpret_cast<uint64_t>(Mapping),
                             reinterpret_cast<uint64_t>(File)};
}

void closeSharedFileMapping(SharedFileMapping& Mapping) noexcept {
    if (Mapping.Base) {
        ::UnmapViewOfFile(Mapping.Base);
    }
    if (Mapping.Handle0) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Mapping.Handle0));
    }
    if (Mapping.Handle1) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Mapping.Handle1));
    }
    Mapping = {};
}

} // namespace infra

#endif // _WIN32
