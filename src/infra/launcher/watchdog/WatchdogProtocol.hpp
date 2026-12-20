// WatchdogProtocol.hpp — 双进程共享的协议枚举与事件结构.
//
// 局面(ESituation)是 watchdog 观测到的事实, 动作(EAction)是策略对局面的
// 处置; 动作集(ActionMask)在启动配置 / 运行期命令 / 代码 resolver 三个层面
// 决定 —— "根据不同的情况选择不同的策略, 运行时决定".

#pragma once

#include <chrono>
#include <cstdint>

namespace pictor::watchdog {

/**
 * @brief 游戏主进程状态(IpcHeader::GameState).
 */
enum class EGameState : uint32_t {
    Starting     = 0,   ///< 客户端已建 IPC, 尚未进入主循环
    Running      = 1,   ///< 首帧心跳起
    Stopping     = 2,   ///< 关闭流程开始
    GracefulStop = 3,   ///< 优雅停止握手(客户端 stop())
    Dead         = 4,   ///< 预留
};

/**
 * @brief watchdog 状态(IpcHeader::Watchdog.WatchdogState).
 */
enum class EWatchdogState : uint32_t {
    Starting   = 0,
    Monitoring = 1,
    Actioning  = 2,
    Stopped    = 3,
};

/**
 * @brief 监控局面(事件类型).
 */
enum class ESituation : uint32_t {
    WatchdogStarted   = 0,   ///< watchdog 启动, 开始监控
    GameConnected     = 1,   ///< 收到首帧心跳
    CheckpointReached = 2,   ///< 预定节点到达
    GameThreadDead    = 3,   ///< 游戏线程死亡(心跳超时/无回应, 进程仍存活)
    ProcessExited     = 4,   ///< 游戏进程退出
    GracefulStop      = 5,   ///< 优雅停止握手
    IpcCorrupted      = 6,   ///< IPC 文件校验失败
    CheckpointOverflow = 7,  ///< 检查点环溢出(丢最旧)
};

/**
 * @brief 处置动作(位掩码, 组合成 ActionMask).
 */
enum class EAction : uint32_t {
    Log                  = 1u << 0,   ///< 结构化局面日志
    FireCallbacks        = 1u << 1,   ///< 回调注册表 dispatch
    TerminateGameProcess = 1u << 2,   ///< 终止卡死的游戏进程
    RestartGame          = 1u << 3,   ///< 重启游戏(原命令行)
    WriteCrashSnapshot   = 1u << 4,   ///< 崩溃快照(文本 + Win32 minidump)
    ExitWatchdog         = 1u << 5,   ///< 收尾退出
};
using ActionMask = uint32_t;

/**
 * @brief GameThreadDead 的 Payload 位标记.
 */
inline constexpr uint32_t GameThreadDeadPayloadHeartbeatStale = 1u;   ///< 心跳超时
inline constexpr uint32_t GameThreadDeadPayloadNoResponse     = 2u;   ///< epoch 回显超时(无回应)

/**
 * @brief ProcessExited 的 Payload 标记.
 */
inline constexpr uint32_t ProcessExitedPayloadTerminated = 1u;   ///< 由 watchdog 终止(此前已快照)

/**
 * @brief 命令环命令(游戏 → watchdog).
 */
enum class EWatchdogCommand : uint32_t {
    SetStrategy            = 1,   ///< Arg0 = ESituation, Arg1 = ActionMask
    ChangeHeartbeatTimeout = 2,   ///< Arg0 = 毫秒
};

/**
 * @brief watchdog 侧事件(回调参数).
 */
struct WatchdogEvent {
    ESituation Situation{ESituation::WatchdogStarted};
    uint64_t   Sequence{0};          ///< 事件序号(watchdog 进程内单调递增)
    uint64_t   TimestampUs{0};       ///< 事件时刻(单调微秒)
    uint32_t   NodeId{0};            ///< CheckpointReached: 节点号
    uint32_t   Payload{0};           ///< 局面相关附加标记
    int32_t    ExitCode{0};          ///< ProcessExited: 游戏退出码
    uint64_t   HeartbeatSequence{0}; ///< 死亡局面: 末次心跳序号
    uint64_t   MissedBeats{0};       ///< 死亡局面: 连续未心跳轮数
    std::chrono::system_clock::time_point WallTime{};   ///< 挂钟时间
};

/**
 * @brief 局面名(日志/诊断).
 */
[[nodiscard]] inline constexpr char const* situationName(ESituation Situation) noexcept {
    switch (Situation) {
        case ESituation::WatchdogStarted:   return "WatchdogStarted";
        case ESituation::GameConnected:     return "GameConnected";
        case ESituation::CheckpointReached: return "CheckpointReached";
        case ESituation::GameThreadDead:    return "GameThreadDead";
        case ESituation::ProcessExited:     return "ProcessExited";
        case ESituation::GracefulStop:      return "GracefulStop";
        case ESituation::IpcCorrupted:      return "IpcCorrupted";
        case ESituation::CheckpointOverflow: return "CheckpointOverflow";
    }
    return "Unknown";
}

/**
 * @brief 客户端错误码.
 */
enum class EWatchdogError : uint32_t {
    AlreadyRunning    = 1,   ///< 另一游戏实例存活(或 pid 复用误判)
    MapFailed         = 2,   ///< IPC 文件创建/映射失败
    EventCreateFailed = 3,   ///< 命名唤醒事件创建失败
    SpawnFailed       = 4,   ///< watchdog 进程拉起失败
    NotRunning        = 5,   ///< 未启动
};

} // namespace pictor::watchdog
