// Win32Utils.cpp — Win32 平台实现文件的共享工具实现(UTF 转换 / 错误文本 / 引号).

#include <infra/platform/backends/win32/Win32Utils.hpp>

#if defined(_WIN32)

#    include <cstdint>

namespace infra::impl {

std::string wideToUtf8(std::wstring_view Wide) {
    if (Wide.empty()) {
        return {};
    }
    int const Size = ::WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string Result(Size > 0 ? static_cast<size_t>(Size) : 0, '\0');
    if (Size > 0) {
        ::WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()),
                              Result.data(), Size, nullptr, nullptr);
    }
    return Result;
}

std::wstring utf8ToWide(std::string_view Utf8) {
    if (Utf8.empty()) {
        return {};
    }
    int const Size = ::MultiByteToWideChar(CP_UTF8, 0, Utf8.data(), static_cast<int>(Utf8.size()),
                                           nullptr, 0);
    std::wstring Result(Size > 0 ? static_cast<size_t>(Size) : 0, L'\0');
    if (Size > 0) {
        ::MultiByteToWideChar(CP_UTF8, 0, Utf8.data(), static_cast<int>(Utf8.size()),
                              Result.data(), Size);
    }
    return Result;
}

std::string win32Error(std::string_view Prefix) {
    DWORD const Code = ::GetLastError();
    wchar_t* Buffer = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                         FORMAT_MESSAGE_IGNORE_INSERTS,
                     nullptr, Code, 0, reinterpret_cast<wchar_t*>(&Buffer), 0, nullptr);
    std::string Message = wideToUtf8(Buffer ? Buffer : L"");
    if (Buffer) {
        ::LocalFree(Buffer);
    }
    while (!Message.empty() && (Message.back() == '\r' || Message.back() == '\n')) {
        Message.pop_back();
    }
    return std::string(Prefix) + " (win32 " + std::to_string(Code) + "): " + Message;
}

std::string quoteCommandLineArg(std::string const& Arg) {
    if (Arg.find_first_of(" \t\"") == std::string::npos) {
        return Arg;
    }
    std::string Result = "\"";
    for (char const C : Arg) {
        if (C == '"') {
            Result += "\\\"";
        } else {
            Result += C;
        }
    }
    Result += '"';
    return Result;
}

} // namespace infra::impl

#endif // _WIN32
