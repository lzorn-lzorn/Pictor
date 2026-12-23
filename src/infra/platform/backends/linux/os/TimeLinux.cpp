// TimeLinux.cpp — Linux 平台时间原语(POSIX 时钟).
//
//   * 单调时钟: clock_gettime(CLOCK_MONOTONIC)(挂起期间通常继续走);
//   * 墙上时钟: clock_gettime(CLOCK_REALTIME);
//   * 睡眠: clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)—— 绝对时间
//     语义, 信号中断(EINTR)重算剩余继续睡;
//   * 线程 CPU 时间: clock_gettime(CLOCK_THREAD_CPUTIME_ID);
//   * cycle counter: x86_64 用 __rdtsc, aarch64 读 CNTVCT_EL0.

#include <infra/platform/time/Time.hpp>

#if defined(__linux__)

#include <cerrno>
#include <cstdint>
#include <ctime>

#if defined(__x86_64__)
#    include <x86intrin.h>
#endif

namespace infra {

namespace {

/// @brief timespec → 微秒.
[[nodiscard]] uint64_t asMicroseconds(timespec const& Ts) noexcept {
    return static_cast<uint64_t>(Ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(Ts.tv_nsec) / 1000ULL;
}

/// @brief clock_gettime 读取指定时钟.
[[nodiscard]] uint64_t getClockMicroseconds(clockid_t Clock) noexcept {
    timespec Ts{};
    if (clock_gettime(Clock, &Ts) != 0) {
        return 0;
    }
    return asMicroseconds(Ts);
}

} // namespace

uint64_t getMonotonicMicroseconds() noexcept {
    return getClockMicroseconds(CLOCK_MONOTONIC);
}

uint64_t getWallClockMicroseconds() noexcept {
    return getClockMicroseconds(CLOCK_REALTIME);
}

void doSleepUntil(uint64_t DeadlineMicroseconds) noexcept {
    timespec const Deadline{
        static_cast<time_t>(DeadlineMicroseconds / 1000000ULL),
        static_cast<long>((DeadlineMicroseconds % 1000000ULL) * 1000ULL)};
    while (true) {
        if (getMonotonicMicroseconds() >= DeadlineMicroseconds) {
            return;
        }
        // TIMER_ABSTIME 绝对时间语义; EINTR(信号中断)重算剩余继续睡
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &Deadline, nullptr) != EINTR) {
            return;
        }
    }
}

void doSleepFor(uint64_t Microseconds) noexcept {
    doSleepUntil(getMonotonicMicroseconds() + Microseconds);
}

uint64_t getThreadCpuMicroseconds() noexcept {
    return getClockMicroseconds(CLOCK_THREAD_CPUTIME_ID);
}

uint64_t getCpuCycles() noexcept {
#if defined(__x86_64__)
    return static_cast<uint64_t>(__rdtsc());
#elif defined(__aarch64__)
    uint64_t Value = 0;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(Value));
    return Value;
#else
    return getMonotonicMicroseconds();
#endif
}

} // namespace infra

#endif // __linux__
