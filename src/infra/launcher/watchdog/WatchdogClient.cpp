// WatchdogClient.cpp — 主进程侧实现(创建 IPC 文件 → 拉起 watchdog → 心跳 /
// 共享日志双写 / 检查点 / 运行期策略命令).
//
// 共享日志双写(游戏优先): forwardLog 经 LogLockCell 的 Game 侧协议直写与
// watchdog 共用的日志文件 —— 冲突时游戏优先, watchdog 让行(其日志可以晚
// 一点). 句柄收口在 stop(): 先置 IsRunning=false 停新写入, 再持 LogMutex
// 等待在途写入完成, 最后 flush + close —— 无悬垂写.

#include <infra/launcher/watchdog/WatchdogClient.hpp>

#include <infra/platform/ipc/NamedEvent.hpp>
#include <infra/platform/process/ProcessHandle.hpp>
#include <infra/platform/system/SystemInfo.hpp>
#include <infra/platform/time/Time.hpp>

#include <cstring>
#include <fstream>
#include <new>
#include <utility>
#include <vector>

namespace pictor::watchdog {
namespace {

// 看门狗可执行文件基名由构建注入(PICTOR_WATCHDOG_EXE_NAME, 随 PICTOR_APP_NAME
// 改名; 见打包策略脚本), 保证主程序与看门狗两边用同一份名字互找.
// 未注入时回退仓库默认名.
#ifndef PICTOR_WATCHDOG_EXE_NAME
#    define PICTOR_WATCHDOG_EXE_NAME "PictorWatchdog"
#endif

/// 游戏侧刷新节奏: 每累计该行数、或距上次刷新超过该时长即 flush(锁外执行).
/// 共享日志的价值在崩溃留存 —— 强杀/崩溃时最多丢最后 ~50ms 的行; 已写进
/// OS 缓存的行进程崩溃不丢, 仅整机掉电会丢.
inline constexpr uint64_t GameLogFlushIntervalLines  = 8;
inline constexpr uint64_t GameLogFlushIntervalMicros = 50000;

std::string joinPath(std::string const& Dir, std::string const& Name) {
    if (Dir.empty()) {
        return Name;
    }
    return Dir + "/" + Name;
}

bool fileExists(std::string const& Path) noexcept {
    std::ifstream File(Path, std::ios::binary);
    return File.good();
}

} // namespace

WatchdogClient& WatchdogClient::self() noexcept {
    static WatchdogClient Client;
    return Client;
}

WatchdogClient::~WatchdogClient() {
    (void)stop();
    infra::closeSharedFileMapping(Map);   // 进程退出时才真正解除映射
}

void WatchdogClient::resolveDefaultPaths(WatchdogClientConfig& InConfig) {
    std::string const ExeDir = infra::getExecutableDirectory();
    if (InConfig.IpcFilePath.empty()) {
        InConfig.IpcFilePath = joinPath(ExeDir, "pictor_watchdog.ipc");
    }
    if (InConfig.LogFilePath.empty()) {
        InConfig.LogFilePath = joinPath(ExeDir, "pictor_watchdog.log");
    }
    if (InConfig.WatchdogExePath.empty()) {
        InConfig.WatchdogExePath = joinPath(ExeDir, infra::appendExecutableSuffix(PICTOR_WATCHDOG_EXE_NAME));
    }
    if (InConfig.ConfigFilePath.empty()) {
        std::string const Candidate = joinPath(ExeDir, "pictor_watchdog.ini");
        if (fileExists(Candidate)) {
            InConfig.ConfigFilePath = Candidate;
        }
    }
    if (InConfig.RestartCommandLine.empty()) {
        InConfig.RestartCommandLine = infra::getProcessCommandLine();
    }
}

std::optional<EWatchdogError> WatchdogClient::initSharedRegion() {
    infra::PlatformError PlatformErr;
    auto Memory = infra::createSharedFileMapping(Config.IpcFilePath, ipc::RegionByteSize,
                                                 PlatformErr);
    if (!Memory) {
        Memory = infra::openSharedFileMapping(Config.IpcFilePath, ipc::RegionByteSize,
                                              PlatformErr);
    }
    if (!Memory) {
        return EWatchdogError::MapFailed;
    }
    Map = std::move(*Memory);
    Region = reinterpret_cast<ipc::IpcRegion*>(Map.Base);

    auto& Header = Region->Header;
    bool const MagicOk = std::memcmp(Header.Magic, ipc::MagicBytes, sizeof(ipc::MagicBytes)) == 0;
    uint32_t const OldPid = MagicOk ? Header.GamePid.load(std::memory_order_relaxed) : 0;
    if (MagicOk && OldPid != 0 && OldPid != infra::getCurrentProcessId() &&
        infra::isPidAlive(OldPid)) {
        // 另一游戏实例存活(极小概率 pid 复用误判; watchdog 换代检测兜底)
        infra::closeSharedFileMapping(Map);
        Region = nullptr;
        return EWatchdogError::AlreadyRunning;
    }

    // 重建共享区域(首次创建, 或接管已死实例的残留; 同进程重复 start 亦然)
    uint32_t const BootId = MagicOk ? Header.GameBootId.load(std::memory_order_relaxed) + 1 : 1;
    if (MagicOk) {
        Region->~IpcRegion();   // trivial, 生命周期卫生
    }
    Region = new (Map.Base) ipc::IpcRegion();
    std::memcpy(Region->Header.Magic, ipc::MagicBytes, sizeof(ipc::MagicBytes));
    Region->Header.ProtocolVersion.store(ipc::CurrentProtocolVersion,
                                         std::memory_order_relaxed);
    Region->Header.GameBootId.store(BootId, std::memory_order_relaxed);
    Region->Header.GamePid.store(infra::getCurrentProcessId(), std::memory_order_relaxed);
    Region->Header.GameThreadId.store(infra::getCurrentThreadId(), std::memory_order_relaxed);
    Region->Header.GameState.store(static_cast<uint32_t>(EGameState::Starting),
                                   std::memory_order_release);
    return std::nullopt;
}

bool WatchdogClient::openSharedLog() noexcept {
    GameLogFile.open(Config.LogFilePath, std::ios::out | std::ios::app);
    if (!GameLogFile) {
        return false;
    }
    SharedLogOpen = true;
    return true;
}

void WatchdogClient::closeSharedLog() noexcept {
    std::lock_guard Lock(LogMutex);
    if (GameLogFile) {
        GameLogFile.flush();
        GameLogFile.close();
    }
    SharedLogOpen = false;
    GameLogLinesSinceFlush = 0;
    GameLogLastFlushUs = 0;
}

bool WatchdogClient::writeSharedLogLine(std::string_view Line) noexcept {
    std::lock_guard Lock(LogMutex);
    if (!SharedLogOpen || !GameLogFile) {
        return false;
    }
    try {
        ipc::acquireLogLockForGame(Region->Header.LogLock);
        GameLogFile.write(Line.data(), static_cast<std::streamsize>(Line.size()));
        ipc::releaseLogLockForGame(Region->Header.LogLock);
        uint64_t const Now = infra::getMonotonicMicroseconds();
        if (++GameLogLinesSinceFlush >= GameLogFlushIntervalLines ||
            Now - GameLogLastFlushUs >= GameLogFlushIntervalMicros) {
            GameLogLinesSinceFlush = 0;
            GameLogLastFlushUs = Now;
            GameLogFile.flush();
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<EWatchdogError> WatchdogClient::spawnWatchdog() {
    uint32_t const DeadMask =
        static_cast<uint32_t>(EAction::Log) |
        static_cast<uint32_t>(EAction::FireCallbacks) |
        static_cast<uint32_t>(EAction::WriteCrashSnapshot) |
        (Config.TerminateOnThreadDead ? static_cast<uint32_t>(EAction::TerminateGameProcess) : 0u) |
        (Config.RestartOnDeath ? static_cast<uint32_t>(EAction::RestartGame) : 0u);
    uint32_t const ExitMask =
        static_cast<uint32_t>(EAction::Log) |
        static_cast<uint32_t>(EAction::FireCallbacks) |
        static_cast<uint32_t>(EAction::WriteCrashSnapshot) |
        (Config.RestartOnDeath ? static_cast<uint32_t>(EAction::RestartGame) : 0u);

    std::vector<std::string> Args;
    auto Add = [&Args](std::string Key, std::string Value) {
        Args.push_back(std::move(Key));
        Args.push_back(std::move(Value));
    };
    Add("--ipc", Config.IpcFilePath);
    Add("--log", Config.LogFilePath);
    Add("--event", WakeEvent.Name);
    Add("--timeout-ms", std::to_string(Config.HeartbeatTimeout.count()));
    Add("--response-ms", std::to_string(Config.ResponseTimeout.count()));
    Add("--policy-dead", std::to_string(DeadMask));
    Add("--policy-exit", std::to_string(ExitMask));
    Add("--terminate-allowed", Config.TerminateOnThreadDead ? "1" : "0");
    Add("--restart-allowed",
        (Config.RestartOnDeath && !Config.RestartCommandLine.empty()) ? "1" : "0");
    if (!Config.RestartCommandLine.empty()) {
        Add("--restart-cmd", Config.RestartCommandLine);
    }
    if (!Config.ConfigFilePath.empty()) {
        Add("--config", Config.ConfigFilePath);
    }

    infra::PlatformError PlatformErr;
    if (!infra::spawnProcess(Config.WatchdogExePath, Args, PlatformErr)) {
        return EWatchdogError::SpawnFailed;
    }
    return std::nullopt;
}

std::optional<EWatchdogError> WatchdogClient::start(WatchdogClientConfig const& InConfig) {
    if (IsRunning.load(std::memory_order_acquire)) {
        return std::nullopt;   // 幂等
    }
    Config = InConfig;
    resolveDefaultPaths(Config);

    if (auto const Error = initSharedRegion()) {
        return Error;
    }

    // 共享日志(游戏侧句柄): 打开失败不阻断监控 —— 引擎日志只丢镜像副本
    if (openSharedLog()) {
        std::string const HeaderLine = "[GAME] ==== Pictor 会话开始 pid=" +
                                       std::to_string(infra::getCurrentProcessId()) + " boot=" +
                                       std::to_string(Region->Header.GameBootId.load(
                                           std::memory_order_relaxed)) +
                                       " ====\n";
        writeSharedLogLine(HeaderLine);   // watchdog 尚未拉起, 无竞争
    }

    infra::PlatformError PlatformErr;
    auto Event = infra::createNamedEvent(
        "PictorWatchdog.Wake." + std::to_string(infra::getCurrentProcessId()), PlatformErr);
    if (!Event) {
        closeSharedLog();
        return EWatchdogError::EventCreateFailed;
    }
    WakeEvent = std::move(*Event);

    if (auto const Error = spawnWatchdog()) {
        infra::closeNamedEvent(WakeEvent);
        return Error;   // 映射保留, 下次 start() 可重试
    }

    // 握手(尽力而为): 等待 watchdog 进入 Monitoring, ≤1.5s; 超时不失败(降级)
    WatchdogMonitoring.store(false, std::memory_order_release);
    for (int Index = 0; Index < 150 && !WatchdogMonitoring.load(std::memory_order_acquire);
         ++Index) {
        infra::doSleepFor(10000);
        if (isWatchdogMonitoring()) {
            WatchdogMonitoring.store(true, std::memory_order_release);
        }
    }

    IsRunning.store(true, std::memory_order_release);
    return std::nullopt;
}

std::optional<EWatchdogError> WatchdogClient::stop() {
    if (!IsRunning.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    IsRunning.store(false, std::memory_order_release);   // 先停新写入
    if (Region) {
        Region->Header.GameState.store(static_cast<uint32_t>(EGameState::GracefulStop),
                                       std::memory_order_release);
    }
    infra::signalNamedEvent(WakeEvent);
    auto const Deadline = std::chrono::steady_clock::now() + Config.StopHandshakeTimeout;
    while (Region && std::chrono::steady_clock::now() < Deadline) {
        if (Region->Header.Watchdog.WatchdogState.load(std::memory_order_acquire) >=
            static_cast<uint32_t>(EWatchdogState::Stopped)) {
            break;
        }
        infra::doSleepFor(10000);
    }
    closeSharedLog();   // 持 LogMutex 收口: 等转发线程在途写完成 → flush + close
    infra::closeNamedEvent(WakeEvent);
    // 映射保留至进程退出(析构): 心跳/检查点路径只读原子, 解除映射有竞态
    return std::nullopt;
}

bool WatchdogClient::isWatchdogMonitoring() const noexcept {
    if (!Region) {
        return false;
    }
    return Region->Header.Watchdog.WatchdogState.load(std::memory_order_acquire) >=
           static_cast<uint32_t>(EWatchdogState::Monitoring);
}

void WatchdogClient::heartbeat() noexcept {
    if (!IsRunning.load(std::memory_order_acquire) || !Region) {
        return;
    }
    auto& Header = Region->Header;
    Header.GameState.store(static_cast<uint32_t>(EGameState::Running),
                           std::memory_order_relaxed);
    Header.Heartbeat.TimestampUs.store(infra::getMonotonicMicroseconds(),
                                       std::memory_order_release);
    Header.Heartbeat.EchoedEpoch.store(Header.Watchdog.Epoch.load(std::memory_order_acquire),
                                       std::memory_order_release);
    Header.Heartbeat.Sequence.fetch_add(1, std::memory_order_acq_rel);   // 发布
    infra::signalNamedEvent(WakeEvent);
}

void WatchdogClient::checkpoint(uint32_t NodeId, uint32_t Payload) noexcept {
    if (!IsRunning.load(std::memory_order_acquire) || !Region) {
        return;
    }
    uint64_t const Sequence = NextCheckpointSequence.fetch_add(1, std::memory_order_relaxed) + 1;
    ipc::pushCheckpoint(Region->Header.CheckpointRing, Region->CheckpointSlots, Sequence,
                        infra::getMonotonicMicroseconds(), NodeId, Payload);
    infra::signalNamedEvent(WakeEvent);
}

bool WatchdogClient::forwardLog(uint32_t LevelPriority, std::string_view Text) noexcept {
    (void)LevelPriority;   // 行已格式化(时间/级别/类别), 保留参数供未来过滤
    if (!IsRunning.load(std::memory_order_acquire) || !Region) {
        return false;
    }
    std::string Line;
    Line.reserve(Text.size() + 8);
    Line.append("[GAME] ").append(Text).push_back('\n');
    return writeSharedLogLine(Line);
}

void WatchdogClient::setStrategy(ESituation Situation, ActionMask Mask) noexcept {
    if (!IsRunning.load(std::memory_order_acquire) || !Region) {
        return;
    }
    uint64_t const Sequence = NextCommandSequence.fetch_add(1, std::memory_order_relaxed) + 1;
    ipc::pushCommand(Region->Header.CommandRing, Region->CommandSlots, Sequence,
                     static_cast<uint32_t>(EWatchdogCommand::SetStrategy),
                     static_cast<uint32_t>(Situation), Mask);
    infra::signalNamedEvent(WakeEvent);
}

void WatchdogClient::setHeartbeatTimeout(uint32_t TimeoutMs) noexcept {
    if (!IsRunning.load(std::memory_order_acquire) || !Region) {
        return;
    }
    uint64_t const Sequence = NextCommandSequence.fetch_add(1, std::memory_order_relaxed) + 1;
    ipc::pushCommand(Region->Header.CommandRing, Region->CommandSlots, Sequence,
                     static_cast<uint32_t>(EWatchdogCommand::ChangeHeartbeatTimeout),
                     TimeoutMs, 0);
    infra::signalNamedEvent(WakeEvent);
}

} // namespace pictor::watchdog
