// Watchdog.hpp — watchdog 进程本体(组合共享日志/回调/策略, 运行监控主循环).

#pragma once

#include <infra/platform/process/ProcessHandle.hpp>

#include <infra/launcher/watchdog/IpcLayout.hpp>
#include <infra/launcher/watchdog/WatchdogCallbacks.hpp>
#include <infra/launcher/watchdog/WatchdogConfig.hpp>
#include <infra/launcher/watchdog/WatchdogLog.hpp>
#include <infra/launcher/watchdog/WatchdogPolicy.hpp>
#include <infra/launcher/watchdog/WatchdogProtocol.hpp>

#include <cstdint>

namespace pictor::watchdog {

/**
 * @brief watchdog 进程本体(进程内单例).
 */
class Watchdog {
public:
    static Watchdog& self() noexcept;

    /**
     * @brief 运行监控循环直至收尾.
     * @param Config 运行配置(parseCommandLine 的产物)
     * @return 进程退出码(0 = 正常收尾)
     */
    int run(WatchdogConfig const& Config) noexcept;

    [[nodiscard]] WatchdogLog& log() noexcept { return Log; }
    [[nodiscard]] WatchdogCallbacks& callbacks() noexcept { return Callbacks; }
    [[nodiscard]] WatchdogPolicy& policy() noexcept { return Policy; }

private:
    Watchdog() = default;

    bool executeSituation(WatchdogEvent& Event) noexcept;   ///< @return true = 应退出
    void logSituation(WatchdogEvent const& Event) noexcept;
    void writeCrashSnapshot(WatchdogEvent const& Event) noexcept;

    // —— 成员 ——
    WatchdogLog       Log;
    WatchdogCallbacks Callbacks;
    WatchdogPolicy    Policy;
    WatchdogConfig    Config;

    ipc::IpcRegion*          Region = nullptr;   ///< 监控运行期有效
    ipc::IpcHeader*          Header = nullptr;
    infra::ProcessHandle     GameProcess;
    uint32_t                 GamePid{0};
    uint32_t                 BootId{0};
    bool                     TerminatedByWatchdog{false};
};

} // namespace pictor::watchdog
