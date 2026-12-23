// NamedEventWin32.cpp — Windows 命名自动重置事件实现.

#include <infra/platform/ipc/NamedEvent.hpp>

#if defined(_WIN32)

#    include <infra/platform/backends/win32/Win32Utils.hpp>
#    include <infra/platform/time/Time.hpp>

namespace infra {

std::optional<NamedEvent> createNamedEvent(std::string const& Name, PlatformError& OutError) {
    HANDLE const Event = ::CreateEventW(nullptr, FALSE /*自动重置*/, FALSE,
                                        infra::impl::utf8ToWide(Name).c_str());
    if (!Event) {
        OutError = {EStatus::Error, infra::impl::win32Error("命名事件创建失败")};
        return std::nullopt;
    }
    return NamedEvent{reinterpret_cast<uint64_t>(Event), Name};
}

std::optional<NamedEvent> openNamedEvent(std::string const& Name, PlatformError& OutError) {
    HANDLE const Event = ::OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE,
                                      infra::impl::utf8ToWide(Name).c_str());
    if (!Event) {
        OutError = {EStatus::Error, infra::impl::win32Error("命名事件打开失败")};
        return std::nullopt;
    }
    return NamedEvent{reinterpret_cast<uint64_t>(Event), Name};
}

void signalNamedEvent(NamedEvent const& Event) noexcept {
    if (Event.valid()) {
        ::SetEvent(reinterpret_cast<HANDLE>(Event.Handle));
    }
}

bool waitNamedEvent(NamedEvent const& Event, uint32_t TimeoutMs) noexcept {
    if (!Event.valid()) {
        doSleepFor(10000);
        return false;
    }
    return ::WaitForSingleObject(reinterpret_cast<HANDLE>(Event.Handle), TimeoutMs) ==
           WAIT_OBJECT_0;
}

void closeNamedEvent(NamedEvent& Event) noexcept {
    if (Event.valid()) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Event.Handle));
    }
    Event = {};
}

} // namespace infra

#endif // _WIN32
