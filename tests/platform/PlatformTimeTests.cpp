// PlatformTimeTests.cpp — 平台时间原语单元测试(无 SDL, headless).
//
// 覆盖: 单调性 / 睡眠下限与上限(粒度回归) / deadline 语义(过去立即返回、
//       未来睡满) / 单调钟推进 / 墙上钟合理性 / 线程 CPU 时间(在跑 vs 在等)
//       / cycle counter 单调.

#include "TestFramework.h"

#include <infra/platform/time/Time.hpp>

#include <cstdint>
#include <vector>

PICTOR_TEST_CASE(PlatformTimeMonotonicNonDecreasing) {
    uint64_t Previous = infra::getMonotonicMicroseconds();
    for (int Index = 0; Index < 1000; ++Index) {
        uint64_t const Now = infra::getMonotonicMicroseconds();
        PICTOR_CHECK(Now >= Previous);
        Previous = Now;
    }
}

PICTOR_TEST_CASE(PlatformTimeSleepLowerBound) {
    // 不早醒: 请求 2ms, 实测 ≥ 1.9ms
    uint64_t const Before = infra::getMonotonicMicroseconds();
    infra::doSleepFor(2000);
    uint64_t const Elapsed = infra::getMonotonicMicroseconds() - Before;
    PICTOR_CHECK(Elapsed >= 1900);
}

PICTOR_TEST_CASE(PlatformTimeSleepUpperBound) {
    // 粒度回归: 2ms 睡眠完成必须显著快于 Windows 默认 15.6ms 粒度
    uint64_t const Before = infra::getMonotonicMicroseconds();
    infra::doSleepFor(2000);
    uint64_t const Elapsed = infra::getMonotonicMicroseconds() - Before;
    PICTOR_CHECK(Elapsed < 8000);
}

PICTOR_TEST_CASE(PlatformTimeSleepUntilDeadline) {
    // 过去的 deadline: 立即返回
    uint64_t const Before = infra::getMonotonicMicroseconds();
    infra::doSleepUntil(Before);  // 已过
    PICTOR_CHECK(infra::getMonotonicMicroseconds() - Before < 200);

    // 未来的 deadline: 睡满
    uint64_t const FutureStart = infra::getMonotonicMicroseconds();
    infra::doSleepUntil(FutureStart + 3000);
    uint64_t const Elapsed = infra::getMonotonicMicroseconds() - FutureStart;
    PICTOR_CHECK(Elapsed >= 2900);
}

PICTOR_TEST_CASE(PlatformTimeMonotonicAdvances) {
    // 睡眠 2ms 后单调钟推进 ≥ 1.9ms
    uint64_t const Before = infra::getMonotonicMicroseconds();
    infra::doSleepFor(2000);
    PICTOR_CHECK(infra::getMonotonicMicroseconds() - Before >= 1900);
}

PICTOR_TEST_CASE(PlatformTimeWallClockSanity) {
    // 2020-01-01 起的微秒(防御性下限, 不依赖当前日期)
    constexpr uint64_t Year2020Micros = 1577836800000000ULL;
    PICTOR_CHECK(infra::getWallClockMicroseconds() > Year2020Micros);
    // 单调钟自开机起, 必然小于 epoch 起的墙上钟
    PICTOR_CHECK(infra::getMonotonicMicroseconds() < infra::getWallClockMicroseconds());
}

PICTOR_TEST_CASE(PlatformTimeThreadCpuInRunVsWait) {
    // busy 段: CPU 时间应占墙钟耗时的可观比例
    uint64_t const BusyStart = infra::getMonotonicMicroseconds();
    uint64_t const CpuStart = infra::getThreadCpuMicroseconds();
    volatile uint64_t Sink = 0;
    uint64_t const SpinEnd = BusyStart + 30000;  // 30ms busy loop
    while (infra::getMonotonicMicroseconds() < SpinEnd) {
        Sink += 1;
    }
    (void)Sink;
    uint64_t const BusyWall = infra::getMonotonicMicroseconds() - BusyStart;
    uint64_t const BusyCpu = infra::getThreadCpuMicroseconds() - CpuStart;
    PICTOR_CHECK(BusyCpu > 0);
    PICTOR_CHECK(BusyCpu <= BusyWall + 2000);       // 不能超过墙钟(含测量误差余量)
    PICTOR_CHECK(BusyCpu * 2 >= BusyWall);          // busy 段 CPU 占比 ≥ 50%

    // sleep 段: CPU 时间几乎不增长
    uint64_t const SleepCpuStart = infra::getThreadCpuMicroseconds();
    infra::doSleepFor(20000);
    uint64_t const SleepCpu = infra::getThreadCpuMicroseconds() - SleepCpuStart;
    PICTOR_CHECK(SleepCpu < BusyCpu);               // 远小于 busy 段
}

PICTOR_TEST_CASE(PlatformTimeCpuCyclesMonotonic) {
    uint64_t Previous = infra::getCpuCycles();
    for (int Index = 0; Index < 100; ++Index) {
        uint64_t const Now = infra::getCpuCycles();
        PICTOR_CHECK(Now >= Previous);
        Previous = Now;
    }
    // 两次调用之间必然推进(兜底实现为单调微秒, 同样满足)
    uint64_t const A = infra::getCpuCycles();
    uint64_t const B = infra::getCpuCycles();
    PICTOR_CHECK(B >= A);
}
