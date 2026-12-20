// NamedEventPosix.cpp — POSIX 命名事件实现.
//
//   * Linux/Android: 命名信号量 sem_open / sem_post / sem_timedwait —— 真
//     正的跨进程唤醒(自动重置语义: 成功等待即消费一次);
//   * Apple: 无 sem_timedwait, 句柄恒无效 —— waitNamedEvent 退化为 10ms
//     短睡眠轮询(watchdog 检查周期粒度下足够).
//
// 命名规则: POSIX 信号量名须以 '/' 开头(内部补齐).

#include <infra/platform/ipc/NamedEvent.hpp>

#if !defined(_WIN32)

#    include <infra/platform/time/Time.hpp>

#    include <cerrno>
#    include <cstring>

#    include <semaphore.h>

namespace infra {
namespace {

std::string asSemaphoreName(std::string const& Name) {
    return Name.empty() || Name.front() == '/' ? Name : "/" + Name;
}

} // namespace

std::optional<NamedEvent> createNamedEvent(std::string const& Name, PlatformError& OutError) {
#    if defined(__APPLE__)
    // Apple 无超时等待原语: 退化轮询, 事件名仅作诊断
    return NamedEvent(0, Name);
#    else
    std::string const SemName = asSemaphoreName(Name);
    sem_t* Sem = ::sem_open(SemName.c_str(), O_CREAT | O_EXCL, 0600, 0);
    if (Sem == SEM_FAILED && errno == EEXIST) {
        // 上一实例残留(崩溃遗留): 移除后重建
        ::sem_unlink(SemName.c_str());
        Sem = ::sem_open(SemName.c_str(), O_CREAT | O_EXCL, 0600, 0);
    }
    if (Sem == SEM_FAILED) {
        OutError = {EStatus::Error,
                    std::string("命名信号量创建失败: ") + std::strerror(errno)};
        return std::nullopt;
    }
    return NamedEvent(reinterpret_cast<uint64_t>(Sem), Name);
#    endif
}

std::optional<NamedEvent> openNamedEvent(std::string const& Name, PlatformError& OutError) {
#    if defined(__APPLE__)
    return NamedEvent(0, Name);
#    else
    std::string const SemName = asSemaphoreName(Name);
    sem_t* Sem = ::sem_open(SemName.c_str(), 0);
    if (Sem == SEM_FAILED) {
        OutError = {EStatus::Error,
                    std::string("命名信号量打开失败: ") + std::strerror(errno)};
        return std::nullopt;
    }
    return NamedEvent(reinterpret_cast<uint64_t>(Sem), Name);
#    endif
}

void signalNamedEvent(NamedEvent const& Event) noexcept {
#    if !defined(__APPLE__)
    if (Event.valid()) {
        ::sem_post(reinterpret_cast<sem_t*>(Event.Handle));
    }
#    else
    (void)Event;
#    endif
}

bool waitNamedEvent(NamedEvent const& Event, uint32_t TimeoutMs) noexcept {
    if (!Event.valid()) {
        doSleepFor(10000);
        return false;
    }
#    if !defined(__APPLE__)
    timespec Ts{};
    ::clock_gettime(CLOCK_REALTIME, &Ts);
    uint64_t const Deadline =
        static_cast<uint64_t>(Ts.tv_sec) * 1000ULL + Ts.tv_nsec / 1000000ULL + TimeoutMs;
    Ts.tv_sec = static_cast<time_t>(Deadline / 1000ULL);
    Ts.tv_nsec = static_cast<long>((Deadline % 1000ULL) * 1000000ULL);
    return ::sem_timedwait(reinterpret_cast<sem_t*>(Event.Handle), &Ts) == 0;
#    else
    return false;
#    endif
}

void closeNamedEvent(NamedEvent& Event) noexcept {
#    if !defined(__APPLE__)
    if (Event.valid()) {
        ::sem_close(reinterpret_cast<sem_t*>(Event.Handle));
        ::sem_unlink(asSemaphoreName(Event.Name).c_str());
    }
#    endif
    Event = {};
}

} // namespace infra

#endif // !_WIN32
