// TimeWin32.cpp — Windows 平台时间原语.
//
//   * 单调时钟: QueryPerformanceCounter(频率惰性缓存一次);
//   * 墙上时钟: GetSystemTimePreciseAsFileTime(Win8+, 100ns 粒度);
//   * 睡眠: 高精度 waitable timer(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION),
//     每线程惰性创建(RAII 随线程退出关闭), 绝对 deadline 语义 —— 不受
//     Sleep 默认 15.6ms 粒度影响, 也不产生 timeBeginPeriod 的全局副作用
//     (与 SDL 内部的粒度管理互不干扰);
//   * 线程 CPU 时间: GetThreadTimes 的 kernel+user 之和;
//   * cycle counter: __rdtsc.
//
// 注: 本文件未在 macOS 开发机编译验证(无 Windows SDK), 语法遵循 Win32 标准
// 用法; Windows CI 构建时若报错请优先核对本文件.

#include <infra/platform/time/Time.hpp>

#if defined(_WIN32)

#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>

#    include <cstdint>
#    include <intrin.h>

namespace infra {

namespace {

/// @brief QPC 频率(惰性缓存一次).
[[nodiscard]] int64_t qpcFrequency() noexcept {
    static int64_t const Frequency = [] {
        LARGE_INTEGER F{};
        QueryPerformanceFrequency(&F);
        return F.QuadPart;
    }();
    return Frequency;
}

/// @brief QPC 当前微秒(单调).
[[nodiscard]] uint64_t getQpcMicroseconds() noexcept {
    LARGE_INTEGER C{};
    QueryPerformanceCounter(&C);
    return static_cast<uint64_t>(C.QuadPart * 1000000 / qpcFrequency());
}

/// @brief 100ns 单位计数 → 微秒(FILETIME 相对时长的转换, 如 CPU 时间).
[[nodiscard]] uint64_t asMicroseconds(FILETIME const& Ft) noexcept {
    ULARGE_INTEGER U{};
    U.LowPart = Ft.dwLowDateTime;
    U.HighPart = Ft.dwHighDateTime;
    return U.QuadPart / 10;
}

/// @brief 1601-01-01 起的 100ns 计数 → 1970-01-01 起的微秒(墙上时钟).
[[nodiscard]] uint64_t asEpochMicroseconds(FILETIME const& Ft) noexcept {
    return asMicroseconds(Ft) - 11644473600000000ULL;
}

/// @brief 每线程一个高精度 waitable timer(RAII, 随线程退出关闭).
struct HighResolutionTimer {
    HANDLE Handle{nullptr};

    HighResolutionTimer() {
        Handle = CreateWaitableTimerExW(nullptr, nullptr,
                                        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS);
    }

    ~HighResolutionTimer() {
        if (Handle) {
            CloseHandle(Handle);
        }
    }
};

[[nodiscard]] HighResolutionTimer& sleepTimer() noexcept {
    thread_local HighResolutionTimer Timer;
    return Timer;
}

} // namespace

uint64_t getMonotonicMicroseconds() noexcept {
    return getQpcMicroseconds();
}

uint64_t getWallClockMicroseconds() noexcept {
    FILETIME Ft{};
    GetSystemTimePreciseAsFileTime(&Ft);  // Win8+; 旧系统可改用 GetSystemTimeAsFileTime
    return asEpochMicroseconds(Ft);
}

void doSleepUntil(uint64_t DeadlineMicroseconds) noexcept {
    HANDLE const Timer = sleepTimer().Handle;
    if (!Timer) {
        // 兜底(创建失败): Sleep 粗粒度 + deadline 重算, 至少不会睡过逻辑
        while (true) {
            uint64_t const Now = getQpcMicroseconds();
            if (Now >= DeadlineMicroseconds) {
                return;
            }
            uint64_t const RemainingMs = (DeadlineMicroseconds - Now) / 1000ULL;
            Sleep(static_cast<DWORD>(RemainingMs == 0 ? 1 : RemainingMs));
        }
    }
    while (true) {
        uint64_t const Now = getQpcMicroseconds();
        if (Now >= DeadlineMicroseconds) {
            return;
        }
        // 负值 = 相对时间(100ns 单位); 循环重算剩余, 提前唤醒自动续睡
        LARGE_INTEGER Due{};
        Due.QuadPart = -static_cast<int64_t>((DeadlineMicroseconds - Now) * 10ULL);
        SetWaitableTimerEx(Timer, &Due, 0, nullptr, nullptr, nullptr, 0);
        WaitForSingleObject(Timer, INFINITE);
    }
}

void doSleepFor(uint64_t Microseconds) noexcept {
    doSleepUntil(getMonotonicMicroseconds() + Microseconds);
}

uint64_t getThreadCpuMicroseconds() noexcept {
    FILETIME Creation{};
    FILETIME Exit{};
    FILETIME Kernel{};
    FILETIME User{};
    if (!GetThreadTimes(GetCurrentThread(), &Creation, &Exit, &Kernel, &User)) {
        return 0;
    }
    return asMicroseconds(Kernel) + asMicroseconds(User);
}

uint64_t getCpuCycles() noexcept {
#    if defined(_M_X64) || defined(_M_IX86)
    return static_cast<uint64_t>(__rdtsc());
#    else
    return getQpcMicroseconds();
#    endif
}

} // namespace infra

#endif // _WIN32
