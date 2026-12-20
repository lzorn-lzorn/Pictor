// WatchdogConfig.hpp — watchdog 启动参数与可选 INI 配置.

#pragma once

#include <infra/launcher/watchdog/WatchdogProtocol.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pictor::watchdog {

/**
 * @brief watchdog 进程运行配置(命令行 + 可选 INI 的合并结果).
 */
struct WatchdogConfig {
    std::string IpcFilePath;                 ///< --ipc(必填)
    std::string LogFilePath;                 ///< --log
    std::string EventName;                   ///< --event(命名唤醒事件)
    std::string RestartCommandLine;          ///< --restart-cmd(死亡重启用)
    uint32_t    HeartbeatTimeoutMs{5000};
    uint32_t    ResponseTimeoutMs{15000};
    uint32_t    CheckIntervalMs{250};
    bool        TerminateAllowed{true};
    bool        RestartAllowed{false};
    std::unordered_map<ESituation, ActionMask> PolicyMasks;   ///< 启动参数/INI 覆盖项
    std::unordered_map<uint32_t, std::string>  CheckpointNames; ///< 节点号 → 名称

    /**
     * @brief 节点号的可读名(未命名时回退 "Node#<id>").
     */
    [[nodiscard]] std::string checkpointName(uint32_t NodeId) const;
};

/**
 * @brief 解析命令行: --ipc --log --event --config --timeout-ms --response-ms
 *        --interval-ms --policy-dead --policy-exit --policy-checkpoint
 *        --policy-graceful --restart-cmd --terminate-allowed --restart-allowed.
 * @param Args argv[1..](不含程序名)
 * @param Out 解析结果(优先级: 命令行 > INI([--config]) > 内建默认)
 * @param OutError 失败原因
 * @return 是否成功(缺 --ipc 或未知参数失败)
 */
bool parseCommandLine(std::vector<std::string> const& Args, WatchdogConfig& Out,
                      std::string& OutError);

/**
 * @brief 可选 INI(节: [general] [policy] [checkpoints]).
 * @return 是否成功(文件无法打开即失败)
 */
bool loadIniFile(std::string const& Path, WatchdogConfig& Out, std::string& OutError);

/**
 * @brief "log,fire_callbacks,terminate,restart,crash_snapshot,exit" → 位掩码.
 */
ActionMask parseActionMask(std::string_view Text);

} // namespace pictor::watchdog
