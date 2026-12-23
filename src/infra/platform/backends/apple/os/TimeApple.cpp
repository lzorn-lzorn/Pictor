// TimeApple.cpp — macOS/iOS 平台时间原语(mach 时间服务).
//
//   * 单调时钟: mach_absolute_time(tick)+ mach_timebase_info 换算;
//   * 墙上时钟: clock_gettime(CLOCK_REALTIME);
//   * 睡眠: mach_wait_until(绝对 tick)—— 绝对时间语义, 无累积漂移;
//   * 线程 CPU 时间: thread_info(THREAD_BASIC_INFO) 的 user+system 之和;
//   * cycle counter: x86_64 用 __rdtsc, Apple Silicon 读 CNTVCT_EL0(用户态可读).

#include <infra/platform/time/Time.hpp>

#if defined(__APPLE__)

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_info.h>

#include <ctime>
#include <cstdint>

#if defined(__x86_64__)
#    include <x86intrin.h>
#endif

namespace infra {

namespace {

/// @brief mach 绝对时间换算系数(惰性初始化一次).
[[nodiscard]] mach_timebase_info_data_t const& timebase() noexcept {
    static mach_timebase_info_data_t const Info = [] {
        mach_timebase_info_data_t Tb{};
        mach_timebase_info(&Tb);
        return Tb;
    }();
    return Info;
}

/// @brief mach tick → 微秒.
/// @note mach_timebase_info 给出的是 tick → 纳秒 的换算(numer/denom),
///       因此再除 1000 得到微秒 —— 直接把乘积当微秒会得到 1000 倍误差.
[[nodiscard]] uint64_t asMicroseconds(uint64_t Ticks) noexcept {
    mach_timebase_info_data_t const& Tb = timebase();
    return Ticks * Tb.numer / Tb.denom / 1000;
}

/// @brief 微秒 → mach tick(睡眠截止点换算).
[[nodiscard]] uint64_t asMachTicks(uint64_t Micros) noexcept {
    mach_timebase_info_data_t const& Tb = timebase();
    return Micros * 1000 * Tb.denom / Tb.numer;
}

/// @brief timespec → 微秒.
[[nodiscard]] uint64_t asMicroseconds(timespec const& Ts) noexcept {
    return static_cast<uint64_t>(Ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(Ts.tv_nsec) / 1000ULL;
}

} // namespace

uint64_t getMonotonicMicroseconds() noexcept {
    return asMicroseconds(mach_absolute_time());
}

uint64_t getWallClockMicroseconds() noexcept {
    timespec Ts{};
    clock_gettime(CLOCK_REALTIME, &Ts);
    return asMicroseconds(Ts);
}

void doSleepUntil(uint64_t DeadlineMicroseconds) noexcept {
    // mach_wait_until 为绝对时间语义: 单次调用即可, 无相对睡眠的漂移问题.
    mach_wait_until(asMachTicks(DeadlineMicroseconds));
}

void doSleepFor(uint64_t Microseconds) noexcept {
    doSleepUntil(getMonotonicMicroseconds() + Microseconds);
}

uint64_t getThreadCpuMicroseconds() noexcept {
    thread_basic_info_data_t Info{};
    mach_msg_type_number_t Count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(mach_thread_self(), THREAD_BASIC_INFO,
                    reinterpret_cast<thread_info_t>(&Info), &Count) != KERN_SUCCESS) {
        return 0;
    }
    return static_cast<uint64_t>(Info.user_time.seconds) * 1000000ULL +
           static_cast<uint64_t>(Info.user_time.microseconds) +
           static_cast<uint64_t>(Info.system_time.seconds) * 1000000ULL +
           static_cast<uint64_t>(Info.system_time.microseconds);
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

#endif // __APPLE__
