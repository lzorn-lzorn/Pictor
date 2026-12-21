// Watchdog.cpp — 监控主循环: 排空命令/检查点环 → 共享日志让行写 → 进程存活
// 与心跳/epoch 回显判定 → 局面事件 → 策略执行 → 死亡接管收尾.
//
// 共享日志(游戏优先): 本进程所有日志经 WatchdogLog 走 LogLockCell 的
// Watchdog 侧协议 —— 游戏在写就让行缓冲, 空闲窗口才落盘, 死亡/优雅停止后
// 无竞争直写残余缓冲并收尾(游戏挂了日志照样完整).

#include <infra/launcher/watchdog/Watchdog.hpp>

#include <infra/platform/ipc/NamedEvent.hpp>
#include <infra/platform/ipc/SharedFileMapping.hpp>
#include <infra/platform/process/ProcessHandle.hpp>
#include <infra/platform/system/SystemInfo.hpp>
#include <infra/platform/time/Time.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <string>

namespace pictor::watchdog {
namespace {

std::string dirOf(std::string const& Path) {
    size_t const Pos = Path.find_last_of("/\\");
    if (Pos == std::string::npos) {
        return ".";
    }
    if (Pos == 0) {
        return "/";
    }
    return Path.substr(0, Pos);
}

std::string formatWallTime(std::chrono::system_clock::time_point Now) {
    using namespace std::chrono;
    // 截断到秒: MSVC 的 %S 会自行输出小数秒, 毫秒由下方 {:03} 单独给出
    auto const Ms = duration_cast<milliseconds>(Now.time_since_epoch()) % 1000;
    return std::format("{}.{:03}", localDateTimeString(Now), Ms.count());
}

std::string formatFileStamp(std::chrono::system_clock::time_point Now) {
    return localFileStampString(Now);
}

} // namespace

Watchdog& Watchdog::self() noexcept {
    static Watchdog Instance;
    return Instance;
}

void Watchdog::logSituation(WatchdogEvent const& Event) noexcept {
    switch (Event.Situation) {
        case ESituation::WatchdogStarted:
            Log.info("局面: watchdog 启动, 开始监控");
            break;
        case ESituation::GameConnected:
            Log.info("局面: 游戏已连接(收到首帧心跳)");
            break;
        case ESituation::CheckpointReached:
            Log.info("局面: 检查点到达 — {} (node={}, payload={}, 事件序号={})",
                     Config.checkpointName(Event.NodeId), Event.NodeId, Event.Payload,
                     Event.Sequence);
            break;
        case ESituation::GameThreadDead:
            Log.error("局面: 游戏线程死亡 — 心跳停更:{} 无回应:{} (missed_beats={}, hb_seq={})",
                      (Event.Payload & GameThreadDeadPayloadHeartbeatStale) ? "是" : "否",
                      (Event.Payload & GameThreadDeadPayloadNoResponse) ? "是" : "否",
                      Event.MissedBeats, Event.HeartbeatSequence);
            break;
        case ESituation::ProcessExited:
            Log.error("局面: 游戏进程退出 — exit_code={}{}", Event.ExitCode,
                      Event.Payload ? " (由 watchdog 终止)" : "");
            break;
        case ESituation::GracefulStop:
            Log.info("局面: 优雅停止握手, 收尾");
            break;
        case ESituation::IpcCorrupted:
            Log.error("局面: IPC 数据损坏");
            break;
        case ESituation::CheckpointOverflow:
            Log.warn("局面: 检查点环溢出(丢最旧), 累计丢弃={}", Event.Payload);
            break;
    }
}

void Watchdog::writeCrashSnapshot(WatchdogEvent const& Event) noexcept {
    try {
        auto const Now = std::chrono::system_clock::now();
        std::string const Dir = dirOf(Log.path());
        std::string const Stamp = formatFileStamp(Now);
        std::string const Path = Dir + "/watchdog_crash_" + Stamp + ".txt";
        std::ofstream File(Path);
        if (!File) {
            Log.warn("崩溃快照文件创建失败: {}", Path);
            return;
        }
        File << "Pictor Watchdog 崩溃快照\n";
        File << "时间: " << formatWallTime(Now) << "\n";
        File << "局面: " << situationName(Event.Situation) << "\n";
        File << "游戏: pid=" << GamePid
             << " thread=" << Header->GameThreadId.load(std::memory_order_relaxed)
             << " state=" << Header->GameState.load(std::memory_order_relaxed) << "\n";
        File << "心跳: seq=" << Event.HeartbeatSequence
             << " last_us=" << Header->Heartbeat.TimestampUs.load(std::memory_order_relaxed)
             << " missed=" << Event.MissedBeats << "\n";
        File << "回显: epoch=" << Header->Watchdog.Epoch.load(std::memory_order_relaxed)
             << " echoed=" << Header->Heartbeat.EchoedEpoch.load(std::memory_order_relaxed)
             << "\n";
        File << "退出码: " << Event.ExitCode << "\n";
        File << "日志锁: owner=" << Header->LogLock.Owner.load(std::memory_order_relaxed)
             << " game_pending=" << Header->LogLock.GamePending.load(std::memory_order_relaxed)
             << " game_writes=" << Header->LogLock.GameWriteCount.load(std::memory_order_relaxed)
             << " watchdog_writes="
             << Header->LogLock.WatchdogWriteCount.load(std::memory_order_relaxed)
             << " watchdog_deferred="
             << Header->LogLock.WatchdogDeferredCount.load(std::memory_order_relaxed)
             << " game_force_reclaims="
             << Header->LogLock.GameForceReclaims.load(std::memory_order_relaxed) << "\n";
        File << "检查点环: write/read/dropped="
             << Header->CheckpointRing.WriteIndex.load(std::memory_order_relaxed) << "/"
             << Header->CheckpointRing.ReadIndex.load(std::memory_order_relaxed) << "/"
             << Header->CheckpointRing.DroppedCount.load(std::memory_order_relaxed) << "\n";

        uint64_t const Write = Header->CheckpointRing.WriteIndex.load(std::memory_order_acquire);
        uint64_t const Read = Header->CheckpointRing.ReadIndex.load(std::memory_order_relaxed);
        uint64_t const Count = Write - Read;
        uint64_t const Show = Count < 32 ? Count : 32;
        File << "最近检查点(" << Show << "):\n";
        for (uint64_t Index = Write - Show; Index < Write; ++Index) {
            ipc::CheckpointSlot const& Slot =
                Region->CheckpointSlots[Index % ipc::CheckpointRingCapacity];
            uint64_t const Seq = Slot.Sequence.load(std::memory_order_acquire);
            if (!Seq) {
                continue;
            }
            File << "  [seq=" << Seq << " node=" << Slot.NodeId << " payload=" << Slot.Payload
                 << "]\n";
        }
        File << "日志尾部: 见共享日志 " << Log.path() << "([GAME] 段为游戏进程直写)\n";
        File.close();
        Log.info("崩溃快照已写入: {}", Path);

        // Win32: 进程仍存活时写全量 minidump(卡死进程在终止前留下可调试转储)
        if (Event.Situation == ESituation::GameThreadDead && GamePid != 0) {
            infra::PlatformError DumpErr;
            std::string const DumpPath = Dir + "/watchdog_crash_" + Stamp + ".dmp";
            if (infra::writeProcessMinidump(GamePid, DumpPath, DumpErr)) {
                Log.info("minidump 已写入: {}", DumpPath);
            } else {
                Log.warn("minidump 写入失败: {}", DumpErr.Message);
            }
        }
    } catch (...) {
        Log.error("崩溃快照写入异常");
    }
}

bool Watchdog::executeSituation(WatchdogEvent& Event) noexcept {
    ActionMask const Mask = Policy.resolve(Event.Situation, Event);
    bool const ShouldExit = (Mask & static_cast<uint32_t>(EAction::ExitWatchdog)) != 0;

    if (Mask & static_cast<uint32_t>(EAction::Log)) {
        logSituation(Event);
    }
    // 被 watchdog 终止的进程: GameThreadDead 阶段已快照(含 minidump), 跳过重复快照
    bool const SkipSnapshot = Event.Situation == ESituation::ProcessExited &&
                              Event.Payload == ProcessExitedPayloadTerminated;
    if ((Mask & static_cast<uint32_t>(EAction::WriteCrashSnapshot)) && !SkipSnapshot) {
        writeCrashSnapshot(Event);
    }
    if (Mask & static_cast<uint32_t>(EAction::FireCallbacks)) {
        Callbacks.dispatch(Event);
    }
    if (Mask & static_cast<uint32_t>(EAction::TerminateGameProcess)) {
        if (Config.TerminateAllowed && GameProcess.valid() && infra::isProcessAlive(GameProcess)) {
            TerminatedByWatchdog = true;
            if (infra::terminateProcess(GameProcess)) {
                Log.warn("已终止卡死的游戏进程(pid={})", GamePid);
            } else {
                Log.error("终止游戏进程失败(pid={})", GamePid);
            }
        }
    }
    if (Mask & static_cast<uint32_t>(EAction::RestartGame)) {
        if (Config.RestartAllowed && !Config.RestartCommandLine.empty()) {
            infra::PlatformError SpawnErr;
            if (infra::spawnProcessCommandLine(Config.RestartCommandLine, SpawnErr)) {
                Log.info("已重启游戏: {}", Config.RestartCommandLine);
                return true;   // 新实例会拉起自己的 watchdog, 本进程收尾退出
            }
            Log.error("重启游戏失败: {}", SpawnErr.Message);
        } else {
            Log.warn("策略要求重启, 但未配置重启命令行或未允许重启");
        }
    }
    return ShouldExit;
}

int Watchdog::run(WatchdogConfig const& InConfig) noexcept {
    Config = InConfig;
    infra::PlatformError PlatformErr;

    // ① IPC 映射与校验(日志须在绑定锁单元后打开 —— 校验失败只能走 stderr,
    //    避免无锁写与游戏进程抢共享日志文件)
    auto Memory = infra::openSharedFileMapping(Config.IpcFilePath, ipc::RegionByteSize,
                                               PlatformErr);
    if (!Memory) {
        std::fprintf(stderr, "[pictor-watchdog] IPC 文件打开失败: %s\n",
                     PlatformErr.Message.c_str());
        return 2;
    }
    Region = static_cast<ipc::IpcRegion*>(Memory->Base);
    Header = &Region->Header;
    if (std::memcmp(Header->Magic, ipc::MagicBytes, sizeof(ipc::MagicBytes)) != 0 ||
        Header->ProtocolVersion.load(std::memory_order_acquire) != ipc::CurrentProtocolVersion) {
        std::fprintf(stderr, "[pictor-watchdog] IPC 文件校验失败(魔数/协议版本不符), watchdog 退出\n");
        infra::closeSharedFileMapping(*Memory);
        return 2;
    }

    // ② 共享日志(绑定日志锁单元后打开: 此后一切日志走游戏优先协议; 打开失败
    //    则退化为 stderr 提示, 监控继续)
    if (!Config.LogFilePath.empty() &&
        !Log.open(Config.LogFilePath, &Header->LogLock, PlatformErr)) {
        std::fprintf(stderr, "[pictor-watchdog] 日志文件打开失败(%s): %s\n",
                     Config.LogFilePath.c_str(), PlatformErr.Message.c_str());
    }
    Callbacks.setErrorSink([](std::string_view Message) {
        Watchdog::self().log().error("{}", Message);
    });

    GamePid = Header->GamePid.load(std::memory_order_acquire);
    BootId = Header->GameBootId.load(std::memory_order_acquire);
    if (GamePid != 0) {
        GameProcess = infra::openProcess(GamePid, PlatformErr).value_or(infra::ProcessHandle());
        if (!GameProcess.valid()) {
            Log.warn("打开游戏进程句柄失败(回退 pid 探测): {}", PlatformErr.Message);
        }
    }

    // ③ 命名唤醒事件(Win32/Linux 真实事件; Apple 退化轮询)
    std::optional<infra::NamedEvent> WakeEvent;
    if (!Config.EventName.empty()) {
        if (auto Event = infra::openNamedEvent(Config.EventName, PlatformErr)) {
            WakeEvent = std::move(*Event);
        } else {
            Log.warn("打开唤醒事件失败(退化为轮询): {}", PlatformErr.Message);
        }
    }

    // ④ 策略: 配置掩码 → 按可用性裁剪终止/重启位
    for (auto const& [Situation, Mask] : Config.PolicyMasks) {
        Policy.setDefaultMask(Situation, Mask);
    }
    if (!Config.TerminateAllowed) {
        Policy.setDefaultMask(ESituation::GameThreadDead,
                              Policy.getMask(ESituation::GameThreadDead) &
                                  ~static_cast<uint32_t>(EAction::TerminateGameProcess));
    }
    if (!(Config.RestartAllowed && !Config.RestartCommandLine.empty())) {
        Policy.setDefaultMask(ESituation::GameThreadDead,
                              Policy.getMask(ESituation::GameThreadDead) &
                                  ~static_cast<uint32_t>(EAction::RestartGame));
        Policy.setDefaultMask(ESituation::ProcessExited,
                              Policy.getMask(ESituation::ProcessExited) &
                                  ~static_cast<uint32_t>(EAction::RestartGame));
    }

    // ⑤ 记录在案 + 首事件
    Log.info("watchdog 启动: game_pid={} boot_id={} 心跳超时={}ms 回应超时={}ms", GamePid,
             BootId, Config.HeartbeatTimeoutMs, Config.ResponseTimeoutMs);
    Header->Watchdog.WatchdogPid.store(infra::getCurrentProcessId(), std::memory_order_relaxed);
    Header->Watchdog.WatchdogState.store(static_cast<uint32_t>(EWatchdogState::Monitoring),
                                         std::memory_order_release);

    uint64_t EventSequence = 1;
    auto MakeEvent = [&](ESituation Situation) {
        WatchdogEvent Event;
        Event.Situation = Situation;
        Event.Sequence = EventSequence++;
        Event.TimestampUs = infra::getMonotonicMicroseconds();
        Event.WallTime = std::chrono::system_clock::now();
        return Event;
    };
    {
        WatchdogEvent Event = MakeEvent(ESituation::WatchdogStarted);
        executeSituation(Event);
    }

    // ⑥ 监控主循环
    bool GameConnected = false;
    bool ThreadDeadFired = false;
    bool LogTakeoverNeeded = false;
    uint64_t LastHeartbeatSequence = 0;
    uint64_t MissedBeats = 0;
    uint64_t LastEchoValue = 0;
    uint64_t LastEchoChangeUs = infra::getMonotonicMicroseconds();   // 从监控开始计时
    uint64_t LastCheckpointDropped =
        Header->CheckpointRing.DroppedCount.load(std::memory_order_relaxed);

    for (;;) {
        if (WakeEvent) {
            (void)infra::waitNamedEvent(*WakeEvent, Config.CheckIntervalMs);
        } else {
            infra::doSleepFor(10000);
        }
        uint64_t const Now = infra::getMonotonicMicroseconds();

        // 换代检测: 新游戏会话接管了同一映射 → 本 watchdog 让位
        if (Header->GameBootId.load(std::memory_order_acquire) != BootId) {
            Log.warn("IPC 映射已被新游戏会话接管, 本 watchdog 退出");
            break;
        }

        // 命令环(运行期策略 / 心跳超时调整)
        ipc::CommandRecord Command;
        while (ipc::tryPopCommand(Header->CommandRing, Region->CommandSlots, Command)) {
            if (Command.Command ==
                    static_cast<uint32_t>(EWatchdogCommand::ChangeHeartbeatTimeout) &&
                Command.Argument0 > 0) {
                Config.HeartbeatTimeoutMs = Command.Argument0;
                Log.info("运行期调整心跳超时: {}ms", Command.Argument0);
            } else {
                Policy.applyCommand(Command.Command, Command.Argument0, Command.Argument1);
                Log.info("运行期策略更新: situation={} mask=0x{:08X}", Command.Argument0,
                         Command.Argument1);
            }
        }

        // 检查点环 → 局面事件
        bool QuitRequested = false;
        ipc::CheckpointRecord Checkpoint;
        while (ipc::tryPopCheckpoint(Header->CheckpointRing, Region->CheckpointSlots,
                                     Checkpoint)) {
            WatchdogEvent Event = MakeEvent(ESituation::CheckpointReached);
            Event.NodeId = Checkpoint.NodeId;
            Event.Payload = Checkpoint.Payload;
            Event.TimestampUs = Checkpoint.TimestampUs;
            if (executeSituation(Event)) {
                QuitRequested = true;
            }
        }
        if (QuitRequested) {
            break;
        }

        // 共享日志: 让行缓冲的空闲窗口批写(游戏优先)
        Log.flushIfIdle();

        // 溢出检测(只记日志, 防回调风暴)
        uint64_t const CheckpointDropped =
            Header->CheckpointRing.DroppedCount.load(std::memory_order_relaxed);
        if (CheckpointDropped != LastCheckpointDropped) {
            LastCheckpointDropped = CheckpointDropped;
            Log.warn("检查点环覆盖丢弃累计 {} 条", CheckpointDropped);
        }

        // 进程存活
        bool const ProcessAlive =
            GameProcess.valid() ? infra::isProcessAlive(GameProcess) : infra::isPidAlive(GamePid);

        // 心跳/回显采样
        uint64_t const HeartbeatSequence = Header->Heartbeat.Sequence.load(std::memory_order_acquire);
        uint64_t const HeartbeatUs = Header->Heartbeat.TimestampUs.load(std::memory_order_acquire);
        uint64_t const EchoedEpoch = Header->Heartbeat.EchoedEpoch.load(std::memory_order_acquire);
        uint32_t const GameState = Header->GameState.load(std::memory_order_acquire);

        // 优雅停止
        if (GameState == static_cast<uint32_t>(EGameState::GracefulStop)) {
            WatchdogEvent Event = MakeEvent(ESituation::GracefulStop);
            Event.HeartbeatSequence = HeartbeatSequence;
            Event.TimestampUs = Now;
            executeSituation(Event);
            break;
        }

        // 进程退出
        if (!ProcessAlive) {
            LogTakeoverNeeded = true;
            WatchdogEvent Event = MakeEvent(ESituation::ProcessExited);
            Event.ExitCode = infra::getProcessExitCode(GameProcess).value_or(-1);
            Event.HeartbeatSequence = HeartbeatSequence;
            Event.TimestampUs = Now;
            Event.Payload = TerminatedByWatchdog ? ProcessExitedPayloadTerminated : 0u;
            executeSituation(Event);
            break;
        }

        // 连接确认
        if (!GameConnected && HeartbeatSequence > 0) {
            GameConnected = true;
            WatchdogEvent Event = MakeEvent(ESituation::GameConnected);
            executeSituation(Event);
        }

        // 心跳新鲜度 / 回显新鲜度
        if (HeartbeatSequence != LastHeartbeatSequence) {
            LastHeartbeatSequence = HeartbeatSequence;
            MissedBeats = 0;
        }
        // 竞态防护: 游戏可能在 watchdog 读取 Now 与本行加载之间写入新心跳,
        // 使 HeartbeatUs 略超前 Now —— 无符号相减会下溢成巨大值, 被误判为
        // "心跳停更"并立即误杀健康进程(曾致 macOS 上启动数秒内随机被杀).
        // 超前说明刚写入, 一律视为新鲜.
        uint64_t const HeartbeatAgeUs = HeartbeatUs <= Now ? Now - HeartbeatUs : 0;
        bool const BeatFresh =
            HeartbeatUs != 0 &&
            HeartbeatAgeUs <= uint64_t(Config.HeartbeatTimeoutMs) * 1000u;
        if (!BeatFresh) {
            ++MissedBeats;
        }
        if (EchoedEpoch != LastEchoValue) {
            LastEchoValue = EchoedEpoch;
            LastEchoChangeUs = Now;
        }
        bool const EchoFresh =
            LastEchoChangeUs != 0 &&
            (Now - LastEchoChangeUs) <= uint64_t(Config.ResponseTimeoutMs) * 1000u;

        // 游戏线程死亡判定(单次沿触发; 恢复后复位)
        if (!ThreadDeadFired && HeartbeatUs != 0 && (!BeatFresh || !EchoFresh)) {
            ThreadDeadFired = true;
            WatchdogEvent Event = MakeEvent(ESituation::GameThreadDead);
            Event.HeartbeatSequence = HeartbeatSequence;
            Event.TimestampUs = Now;
            Event.MissedBeats = MissedBeats;
            Event.Payload =
                (!BeatFresh ? GameThreadDeadPayloadHeartbeatStale : 0u) |
                (!EchoFresh ? GameThreadDeadPayloadNoResponse : 0u);
            if (executeSituation(Event)) {
                break;
            }
        }
        if (ThreadDeadFired && BeatFresh && EchoFresh) {
            ThreadDeadFired = false;
            Log.info("游戏线程恢复心跳(seq={}), 死亡判定复位", HeartbeatSequence);
        }

        // 轮次推进
        Header->Watchdog.Epoch.fetch_add(1, std::memory_order_acq_rel);
        Header->Watchdog.LastCheckUs.store(Now, std::memory_order_release);
    }

    // ⑦ 收尾: 死亡接管复位锁 → 排空检查点 → 落盘 → 标记退出
    if (LogTakeoverNeeded) {
        ipc::resetLogLockAfterGameDeath(Header->LogLock);
        Log.error("检测到游戏进程死亡, watchdog 接管共享日志");
    }
    ipc::CheckpointRecord Checkpoint;
    while (ipc::tryPopCheckpoint(Header->CheckpointRing, Region->CheckpointSlots, Checkpoint)) {
        Log.info("收尾排空检查点: node={} payload={} seq={}", Checkpoint.NodeId,
                 Checkpoint.Payload, Checkpoint.Sequence);
    }
    Log.info("共享日志锁统计: 游戏写 {} 行 / watchdog 写 {} 批 / 让行 {} 次 / 游戏强抢 {} 次",
             Header->LogLock.GameWriteCount.load(std::memory_order_relaxed),
             Header->LogLock.WatchdogWriteCount.load(std::memory_order_relaxed),
             Header->LogLock.WatchdogDeferredCount.load(std::memory_order_relaxed),
             Header->LogLock.GameForceReclaims.load(std::memory_order_relaxed));
    Header->Watchdog.WatchdogState.store(static_cast<uint32_t>(EWatchdogState::Stopped),
                                         std::memory_order_release);
    Log.info("监控结束(watchdog 退出)");
    Log.close();
    if (WakeEvent) {
        infra::closeNamedEvent(*WakeEvent);
    }
    infra::closeProcessHandle(GameProcess);
    infra::closeSharedFileMapping(*Memory);
    return 0;
}

} // namespace pictor::watchdog
