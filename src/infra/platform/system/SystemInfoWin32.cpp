// SystemInfoWin32.cpp — Windows 系统信息原语实现.

#include <infra/platform/system/SystemInfo.hpp>

#if defined(_WIN32)

#    include <infra/platform/detail/Win32Utils.hpp>

namespace infra {

uint32_t getCurrentProcessId() noexcept {
    return ::GetCurrentProcessId();
}

uint32_t getCurrentThreadId() noexcept {
    return ::GetCurrentThreadId();
}

std::string getExecutableDirectory() {
    // 固定大缓冲区: GetModuleFileNameW 不接受 NULL 缓冲区返回所需长度
    // (该模式仅 GetCurrentDirectoryW 支持), 直接用 32K 缓冲一次取全.
    std::wstring Buffer(32768, L'\0');
    DWORD const Length = ::GetModuleFileNameW(nullptr, Buffer.data(),
                                              static_cast<DWORD>(Buffer.size()));
    if (Length == 0) {
        return getTempDirectory();
    }
    Buffer.resize(Length);
    size_t const Pos = Buffer.find_last_of(L"\\/");
    if (Pos == std::wstring::npos) {
        return infra::detail::wideToUtf8(Buffer);
    }
    return infra::detail::wideToUtf8(Buffer.substr(0, Pos));
}

std::string getProcessCommandLine() {
    return infra::detail::wideToUtf8(::GetCommandLineW());
}

std::string getTempDirectory() {
    wchar_t Buffer[MAX_PATH]{};
    DWORD const Length = ::GetTempPathW(MAX_PATH, Buffer);
    if (Length == 0) {
        return ".";
    }
    std::wstring Path(Buffer, Length);
    if (!Path.empty() && (Path.back() == L'\\' || Path.back() == L'/')) {
        Path.pop_back();
    }
    return infra::detail::wideToUtf8(Path);
}

std::string appendExecutableSuffix(std::string const& Name) {
    return Name + ".exe";
}

} // namespace infra

#endif // _WIN32
