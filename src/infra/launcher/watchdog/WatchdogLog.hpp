// WatchdogLog.hpp — watchdog 侧的共享日志写入器(头文件实现).
//
// 与游戏进程共享同一日志文件; 写入遵守 IpcLayout.hpp 的"游戏优先"锁协议:
//   * 游戏有写意图 / 持锁 / 刚写完(宽限期内)→ watchdog 一律让行, 自己的行
//     进内存缓冲 —— watchdog 的日志永远可以晚一点;
//   * 空闲窗口 → 单批(≤ MaxBatchBytes)写出, 锁内绝不 fsync(fsync 放锁外,
//     不占游戏时间);
//   * 缓冲滞留超过 ForceAfterUs 或超容量上限 → 逃生舱强制抢一次批(游戏至多
//     等一个批次, 不会饿死 watchdog);
//   * 游戏死亡 / 优雅停止后(close)无竞争直写残余缓冲并收尾 —— 游戏挂了
//     日志照样完整.
//
// 线程安全(互斥), 全部写路径 noexcept; 文件由 watchdog 独占句柄追加写.

#pragma once

#include <infra/platform/PlatformTypes.hpp>

#include <infra/launcher/watchdog/IpcLayout.hpp>

#include <chrono>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace pictor::watchdog {

class WatchdogLog {
public:
    /**
     * @brief 打开共享日志文件并绑定日志锁单元.
     * @param Path 日志文件路径
     * @param Cell IPC 内的 LogLockCell(空指针则退化为无锁直写)
     * @param OutError 失败时写入结构化错误
     */
    bool open(std::string const& Path, ipc::LogLockCell* Cell, infra::PlatformError& OutError) {
        PathValue = Path;
        LockCell = Cell;
        File.open(Path, std::ios::out | std::ios::app);
        if (!File) {
            OutError = {infra::EStatus::Error, "无法打开共享日志文件: " + Path};
            return false;
        }
        return true;
    }

    /**
     * @brief 收尾(游戏已死或已停写, 无竞争): 直写残余缓冲 → flush → close(幂等).
     */
    void close() noexcept {
        std::lock_guard Lock(BufferMutex);
        if (File && !Buffer.empty()) {
            File.write(Buffer.data(), static_cast<std::streamsize>(Buffer.size()));
            Buffer.clear();
        }
        if (File) {
            File.flush();
            File.close();
        }
    }

    [[nodiscard]] bool isOpen() const noexcept { return File.is_open(); }
    [[nodiscard]] std::string const& path() const noexcept { return PathValue; }

    /**
     * @brief watchdog 因让行而延后的写行数(诊断).
     */
    [[nodiscard]] uint64_t deferredCount() const noexcept {
        std::lock_guard Lock(BufferMutex);
        return DeferredCount;
    }

    template <typename... Args>
    void info(std::format_string<Args...> Format, Args&&... ArgsValue) noexcept {
        writeLine("WATCHDOG", "Info", std::format(Format, std::forward<Args>(ArgsValue)...));
    }

    template <typename... Args>
    void warn(std::format_string<Args...> Format, Args&&... ArgsValue) noexcept {
        writeLine("WATCHDOG", "Warning", std::format(Format, std::forward<Args>(ArgsValue)...));
    }

    template <typename... Args>
    void error(std::format_string<Args...> Format, Args&&... ArgsValue) noexcept {
        writeLine("WATCHDOG", "Error", std::format(Format, std::forward<Args>(ArgsValue)...));
    }

    /**
     * @brief 监控循环每轮调用: 有缓冲时找空闲窗口批写; 滞留过久走逃生舱.
     */
    void flushIfIdle() noexcept {
        std::lock_guard Lock(BufferMutex);
        if (Buffer.empty()) {
            return;
        }
        uint64_t const Now = infra::getMonotonicMicroseconds();
        bool const Force = LastDeferredUs != 0 && Now - LastDeferredUs > ForceAfterUs;
        if (tryFlushLocked(Force)) {
            LastDeferredUs = 0;
            return;
        }
        if (LastDeferredUs == 0) {
            LastDeferredUs = Now;
        }
    }

private:
    void writeLine(std::string_view Tag, std::string_view Level, std::string_view Text) noexcept {
        try {
            using namespace std::chrono;
            system_clock::time_point const Now = system_clock::now();
            // 截断到秒: MSVC 的 %S 会自行输出小数秒, 毫秒由下方 {:03} 单独给出
            auto const Local = zoned_time(current_zone(), time_point_cast<seconds>(Now));
            auto const Ms = duration_cast<milliseconds>(Now.time_since_epoch()) % 1000;
            std::string Line = std::format("[{:%Y-%m-%d %H:%M:%S}.{:03}] [{}][{}] {}\n",
                                           Local, Ms.count(), Tag, Level, Text);
            std::lock_guard Lock(BufferMutex);
            Buffer += Line;
            if (tryFlushLocked(false)) {   // 空闲窗口: 立即批写
                LastDeferredUs = 0;
                return;
            }
            ++DeferredCount;               // 让行(游戏优先)
            if (LastDeferredUs == 0) {
                LastDeferredUs = infra::getMonotonicMicroseconds();
            }
            if (Buffer.size() > BufferForceCap) {
                tryFlushLocked(true);      // 容量逃生舱(不强求本行立即落盘)
            }
        } catch (...) {
            // 日志绝不抛出(内存耗尽时静默丢弃)
        }
    }

    // 持 BufferMutex; 成功获得锁则写单批(≤ MaxBatchBytes)并释放, 锁外 fsync.
    // Force = true: 忽略游戏意图与宽限期(仍不抢游戏已持有的锁).
    bool tryFlushLocked(bool Force) noexcept {
        if (!File || !LockCell) {
            Buffer.clear();                // 无文件: 丢弃缓冲防胀
            return true;
        }
        bool const Acquired = Force
            ? ipc::tryForceAcquireLogLockForWatchdog(*LockCell)
            : ipc::tryAcquireLogLockForWatchdog(*LockCell, ipc::WatchdogLogIdleGraceMicroseconds);
        if (!Acquired) {
            LockCell->WatchdogDeferredCount.fetch_add(1, std::memory_order_relaxed);
            return false;                  // 游戏在写/将要写: 让行
        }
        try {
            size_t const Count = Buffer.size() < MaxBatchBytes ? Buffer.size() : MaxBatchBytes;
            File.write(Buffer.data(), static_cast<std::streamsize>(Count));   // 锁内只写, 不 fsync
            Buffer.erase(0, Count);
        } catch (...) {
        }
        ipc::releaseLogLockForWatchdog(*LockCell);
        File.flush();                      // 锁外 fsync(不占游戏时间)
        return Buffer.empty();
    }

    // —— 成员 ——
    mutable std::mutex BufferMutex;
    std::ofstream      File;
    ipc::LogLockCell*  LockCell{nullptr};
    std::string        Buffer;
    std::string        PathValue;
    uint64_t           DeferredCount{0};
    uint64_t           LastDeferredUs{0};
    size_t const       BufferForceCap{256 * 1024};   ///< 让行缓冲上限(逃生舱)
    size_t const       MaxBatchBytes{64 * 1024};     ///< 单批写出上限(不阻塞游戏)
    uint64_t const     ForceAfterUs{1000 * 1000};    ///< 缓冲滞留 > 1s → 逃生舱
};

} // namespace pictor::watchdog
