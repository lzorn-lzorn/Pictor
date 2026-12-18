// TimeGeneric.cpp — 平台时间原语兜底实现(std::chrono).
//
// 服务对象: 无专用实现的平台(BSD / 未知目标 / CI). 精度与睡眠粒度不保证:
//   * getThreadCpuMicroseconds 兜底为进程级 CPU 时间(std::clock, 粗粒度);
//   * getCpuCycles 兜底为单调微秒;
//   * doSleepUntil 依赖 std::this_thread::sleep_until(Windows 上受 15.6ms
//     默认粒度影响 —— Windows 有专用实现, 不会走到本文件).

#include <infra/platform/time/Time.hpp>

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__)

#include <chrono>
#include <ctime>
#include <thread>

namespace infra {

namespace {

/// @brief steady_clock 当前微秒.
[[nodiscard]] uint64_t getSteadyMicroseconds() noexcept {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace

uint64_t getMonotonicMicroseconds() noexcept {
    return getSteadyMicroseconds();
}

uint64_t getWallClockMicroseconds() noexcept {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

void doSleepUntil(uint64_t DeadlineMicroseconds) noexcept {
    using Clock = std::chrono::steady_clock;
    Clock::time_point const Deadline(std::chrono::microseconds(DeadlineMicroseconds));
    while (true) {
        Clock::time_point const Now = Clock::now();
        if (Now >= Deadline) {
            return;
        }
        std::this_thread::sleep_until(Deadline);  // 提前唤醒 → 循环重算
    }
}

void doSleepFor(uint64_t Microseconds) noexcept {
    doSleepUntil(getMonotonicMicroseconds() + Microseconds);
}

uint64_t getThreadCpuMicroseconds() noexcept {
    // 兜底: 进程级 CPU 时间(粗粒度, 非线程级)
    std::clock_t const Clocks = std::clock();
    if (Clocks == static_cast<std::clock_t>(-1)) {
        return 0;
    }
    return static_cast<uint64_t>(Clocks) * 1000000ULL / CLOCKS_PER_SEC;
}

uint64_t getCpuCycles() noexcept {
    return getSteadyMicroseconds();
}

} // namespace infra

#endif // 无专用实现的平台
