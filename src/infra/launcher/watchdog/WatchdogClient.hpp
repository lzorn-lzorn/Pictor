// WatchdogClient.hpp — 主进程侧 watchdog 客户端(Infra 底座在 boot 时启动).
//
// 职责:
//   * 启动: 创建/接管 IPC 文件 → 打开共享日志(追加) → 拉起 watchdog 进程
//     → 握手;
//   * 心跳: 游戏线程每帧写时间戳并回显 watchdog epoch(往返回应);
//   * 共享日志: 游戏进程与 watchdog 同时写同一文件 —— 冲突时游戏优先
//     (forwardLog 经 LogLockCell 的 Game 侧协议直写, watchdog 让行);
//   * 检查点 / 运行期策略命令.
//
// 线程契约:
//   * start / stop — 主线程(InfraDriver boot/shutdown)
//   * heartbeat    — 游戏线程(每帧, pollFrameInput)
//   * forwardLog   — 日志后台线程(Logger sink)
//   * checkpoint / setStrategy / setHeartbeatTimeout — 游戏线程
// 失败语义: 全部 API 返回 std::optional<EWatchdogError>, 不抛出 —— 监控是
// 尽力而为服务, 启动失败引擎照常运行; 共享日志是主进程日志的镜像, 其故障
// 绝不回灌引擎日志.
//
// 映射生命周期: stop() 保留映射至进程退出(析构), 避免日志线程转发途中解除
// 映射造成越界; 重复 start()(多轮 boot 测试)会接管重建区域. 共享日志句柄
// 在 stop() 内互斥收口(与转发线程握手), 无悬垂写.

#pragma once

#include <infra/common/Export.hpp>
#include <infra/platform/ipc/NamedEvent.hpp>
#include <infra/platform/ipc/SharedFileMapping.hpp>

#include <infra/launcher/watchdog/IpcLayout.hpp>
#include <infra/launcher/watchdog/WatchdogProtocol.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace pictor::watchdog {

/**
 * @brief 客户端启动配置(默认路径均在可执行文件目录).
 */
struct WatchdogClientConfig {
    std::string IpcFilePath{};                 ///< 空 → 可执行文件目录/pictor_watchdog.ipc
    std::string LogFilePath{};                 ///< 空 → 可执行文件目录/pictor_watchdog.log
    std::string WatchdogExePath{};             ///< 空 → 可执行文件目录/PictorWatchdog(.exe)
    std::string ConfigFilePath{};              ///< 空 → 可执行文件目录/pictor_watchdog.ini(存在才传)
    std::string RestartCommandLine{};          ///< 空 → 本进程命令行(死亡重启用)
    std::chrono::milliseconds HeartbeatTimeout{5000};    ///< 心跳超时 → GameThreadDead
    std::chrono::milliseconds ResponseTimeout{15000};    ///< epoch 回显超时 → 无回应
    std::chrono::milliseconds StopHandshakeTimeout{500}; ///< 优雅停止握手等待
    bool TerminateOnThreadDead{true};          ///< 卡死时允许 watchdog 终止本进程
    bool RestartOnDeath{false};                ///< 死亡时允许 watchdog 重启游戏
};

/**
 * @brief 主进程侧 watchdog 客户端(进程内单例, 游戏侧 API 同一入口).
 */
class PICTOR_CORE_API WatchdogClient {
public:
    static WatchdogClient& self() noexcept;

    WatchdogClient(WatchdogClient const&) = delete;
    WatchdogClient& operator=(WatchdogClient const&) = delete;

    /**
     * @brief 创建/接管 IPC 文件并拉起 watchdog 进程(幂等; 重复调用直接成功).
     * @param Config 启动配置(默认参数即常规用法)
     * @return 失败返回错误码(不抛出; 调用方决定降级策略)
     */
    std::optional<EWatchdogError> start(WatchdogClientConfig const& Config = {});

    /**
     * @brief 优雅停止: GracefulStop 握手 → 收口共享日志句柄 → 关闭唤醒事件.
     * @return 失败返回错误码(恒 nullopt 于已启动状态)
     */
    std::optional<EWatchdogError> stop();

    [[nodiscard]] bool isRunning() const noexcept {
        return IsRunning.load(std::memory_order_acquire);
    }

    /**
     * @brief watchdog 是否已进入 Monitoring(启动握手结果, 尽力而为).
     */
    [[nodiscard]] bool isWatchdogMonitoring() const noexcept;

    /**
     * @brief 共享日志文件(游戏侧句柄)是否可用.
     * @note 打开失败不阻断监控 —— 引擎日志只丢失镜像副本.
     */
    [[nodiscard]] bool isSharedLogOpen() const noexcept { return SharedLogOpen; }

    /**
     * @brief 游戏线程每帧调用: 时间戳 + 回显 watchdog epoch + 序号(发布标记).
     */
    void heartbeat() noexcept;

    /**
     * @brief 预定节点打点.
     * @param NodeId 节点号(游戏自定义枚举)
     * @param Payload 附加载荷
     */
    void checkpoint(uint32_t NodeId, uint32_t Payload = 0) noexcept;

    /**
     * @brief 日志转发(由 InfraDriver 注册的 Logger sink 调用, 日志线程):
     *        以游戏优先的锁协议直写共享日志文件.
     * @param LevelPriority 日志级别优先级(行已格式化, 暂仅作未来过滤用)
     * @param Text 已格式化整行(不含换行)
     * @return 是否已写入
     */
    bool forwardLog(uint32_t LevelPriority, std::string_view Text) noexcept;

    /**
     * @brief 运行期切换某局面的处置策略(经命令环下发给 watchdog).
     * @param Situation 目标局面
     * @param Mask 新动作集(位掩码)
     */
    void setStrategy(ESituation Situation, ActionMask Mask) noexcept;

    /**
     * @brief 运行期调整心跳超时.
     * @param TimeoutMs 新心跳超时(毫秒)
     */
    void setHeartbeatTimeout(uint32_t TimeoutMs) noexcept;

private:
    WatchdogClient() = default;
    ~WatchdogClient();

    std::optional<EWatchdogError> initSharedRegion();
    std::optional<EWatchdogError> spawnWatchdog();
    static void resolveDefaultPaths(WatchdogClientConfig& InConfig);
    bool openSharedLog() noexcept;
    void closeSharedLog() noexcept;
    bool writeSharedLogLine(std::string_view Line) noexcept;

    // —— 成员 ——
    std::atomic<bool>        IsRunning{false};
    std::atomic<bool>        WatchdogMonitoring{false};
    WatchdogClientConfig     Config;
    infra::SharedFileMapping Map;
    infra::NamedEvent        WakeEvent;
    ipc::IpcRegion*          Region = nullptr;
    mutable std::mutex       LogMutex;                  // 串行化转发线程与 stop() 收口
    std::ofstream            GameLogFile;
    uint64_t                 GameLogLinesSinceFlush{0};
    uint64_t                 GameLogLastFlushUs{0};
    bool                     SharedLogOpen{false};
    std::atomic<uint64_t>    NextCheckpointSequence{0};
    std::atomic<uint64_t>    NextCommandSequence{0};
};

} // namespace pictor::watchdog
