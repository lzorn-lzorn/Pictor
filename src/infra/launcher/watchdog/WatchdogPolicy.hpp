// WatchdogPolicy.hpp — 局面 → 动作集的策略引擎(头文件实现).
//
// 三层决策, 后层覆盖前层:
//   1. 内建默认表(编译期);
//   2. 启动参数 / INI / 运行期 IPC 命令(setDefaultMask);
//   3. 代码级 resolver(优先级最高, 供二次开发 —— "根据不同的情况选择不同
//      的策略, 运行时决定"的最终落点).
//
// 线程契约: 全部调用来自 watchdog 监控线程; resolve 在锁内调用 resolver ——
// resolver 不得重入 policy.

#pragma once

#include <infra/launcher/watchdog/WatchdogProtocol.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>

namespace pictor::watchdog {

class WatchdogPolicy {
public:
    using Resolver = std::function<ActionMask(ESituation, WatchdogEvent const&)>;

    WatchdogPolicy() {
        buildDefaults();
    }

    /**
     * @brief 覆盖某局面的默认动作集(配置 / 运行期命令层).
     */
    void setDefaultMask(ESituation Situation, ActionMask Mask) {
        std::lock_guard Lock(Mutex);
        Masks[static_cast<uint32_t>(Situation)] = Mask;
    }

    /**
     * @brief 读取某局面的当前动作集.
     */
    [[nodiscard]] ActionMask getMask(ESituation Situation) const {
        std::lock_guard Lock(Mutex);
        return Masks[static_cast<uint32_t>(Situation)];
    }

    /**
     * @brief 安装代码级 resolver(优先级最高; 空 std::function 表示未安装).
     */
    void setResolver(Resolver Resolver) {
        std::lock_guard Lock(Mutex);
        ResolverValue = std::move(Resolver);
    }

    /**
     * @brief IPC 命令入口(命令环消费方).
     */
    void applyCommand(uint32_t Command, uint32_t Argument0, uint32_t Argument1) {
        if (Command == static_cast<uint32_t>(EWatchdogCommand::SetStrategy)) {
            setDefaultMask(static_cast<ESituation>(Argument0), Argument1);
        }
    }

    /**
     * @brief 解析局面的动作集.
     * @param Situation 局面
     * @param Event 事件(供 resolver 按细节抉择, 如不同节点不同策略)
     * @return 动作集掩码
     */
    [[nodiscard]] ActionMask resolve(ESituation Situation, WatchdogEvent const& Event) const {
        std::lock_guard Lock(Mutex);
        if (ResolverValue) {
            return ResolverValue(Situation, Event);
        }
        return Masks[static_cast<uint32_t>(Situation)];
    }

private:
    void buildDefaults() {
        Masks[static_cast<uint32_t>(ESituation::WatchdogStarted)] =
            static_cast<uint32_t>(EAction::Log);
        Masks[static_cast<uint32_t>(ESituation::GameConnected)] =
            static_cast<uint32_t>(EAction::Log);
        Masks[static_cast<uint32_t>(ESituation::CheckpointReached)] =
            static_cast<uint32_t>(EAction::Log) | static_cast<uint32_t>(EAction::FireCallbacks);
        Masks[static_cast<uint32_t>(ESituation::GameThreadDead)] =
            static_cast<uint32_t>(EAction::Log) | static_cast<uint32_t>(EAction::FireCallbacks) |
            static_cast<uint32_t>(EAction::WriteCrashSnapshot) |
            static_cast<uint32_t>(EAction::TerminateGameProcess) |
            static_cast<uint32_t>(EAction::RestartGame);
        Masks[static_cast<uint32_t>(ESituation::ProcessExited)] =
            static_cast<uint32_t>(EAction::Log) | static_cast<uint32_t>(EAction::FireCallbacks) |
            static_cast<uint32_t>(EAction::WriteCrashSnapshot) |
            static_cast<uint32_t>(EAction::RestartGame);
        Masks[static_cast<uint32_t>(ESituation::GracefulStop)] =
            static_cast<uint32_t>(EAction::Log) | static_cast<uint32_t>(EAction::ExitWatchdog);
        Masks[static_cast<uint32_t>(ESituation::IpcCorrupted)] =
            static_cast<uint32_t>(EAction::Log) | static_cast<uint32_t>(EAction::ExitWatchdog);
        Masks[static_cast<uint32_t>(ESituation::CheckpointOverflow)] =
            static_cast<uint32_t>(EAction::Log);
    }

    // —— 成员 ——
    mutable std::mutex         Mutex;
    std::array<ActionMask, 8>  Masks{};
    Resolver                   ResolverValue;
};

} // namespace pictor::watchdog
