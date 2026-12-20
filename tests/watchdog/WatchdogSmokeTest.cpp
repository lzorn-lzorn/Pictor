// WatchdogSmokeTest.cpp — watchdog 端到端冒烟测试.
//
// 覆盖:
//   场景 A(单进程): 客户端启动(IPC 创建 + watchdog 拉起 + 握手)→ 心跳 /
//     检查点打点 / 游戏日志直写(共享日志双写)→ 停心跳 1.5s 触发
//     GameThreadDead(终止禁用)→ 恢复心跳(判定复位)→ 优雅停止 → 校验
//     共享日志含全部关键痕迹([GAME] 游戏直写与 [WATCHDOG] 让行写并存).
//   场景 B(子进程): 子进程启动客户端后 std::abort 模拟崩溃 → watchdog 检测
//     ProcessExited、写崩溃快照、接管共享日志收尾.
//
// 用法: WatchdogSmokeTest <PictorWatchdog 路径>
//       WatchdogSmokeTest <PictorWatchdog 路径> --die <工作目录>   (崩溃子进程)

#include <infra/platform/process/ProcessHandle.hpp>
#include <infra/platform/system/SystemInfo.hpp>
#include <infra/platform/time/Time.hpp>

#include <infra/launcher/watchdog/WatchdogClient.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#endif

using namespace pictor::watchdog;

namespace {

struct SmokeResult {
    int Passed{0};
    int Failed{0};
};

void check(bool Condition, char const* Name, SmokeResult& Result) {
    if (Condition) {
        ++Result.Passed;
        std::printf("[PASS] %s\n", Name);
    } else {
        ++Result.Failed;
        std::printf("[FAIL] %s\n", Name);
    }
}

bool logContains(std::string const& Path, std::string const& Token) {
    std::ifstream File(Path);
    if (!File) {
        return false;
    }
    std::string Content((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    return Content.find(Token) != std::string::npos;
}

bool waitFor(bool (*Condition)(void*), void* Context, uint64_t TimeoutMs) {
    uint64_t const Deadline = infra::getMonotonicMicroseconds() + TimeoutMs * 1000u;
    while (infra::getMonotonicMicroseconds() < Deadline) {
        if (Condition(Context)) {
            return true;
        }
        infra::doSleepFor(50000);
    }
    return Condition(Context);
}

struct LogTokenWait {
    std::string const* Path;
    std::string const* Token;
};

bool hasLogToken(void* Context) {
    auto const* Wait = static_cast<LogTokenWait*>(Context);
    return logContains(*Wait->Path, *Wait->Token);
}

int runDieChild(std::string const& WatchdogExePath, std::string const& Dir) {
    WatchdogClientConfig Config;
    Config.IpcFilePath = Dir + "/smoke_die.ipc";
    Config.LogFilePath = Dir + "/smoke_die.log";
    Config.WatchdogExePath = WatchdogExePath;
    Config.HeartbeatTimeout = std::chrono::milliseconds(800);
    Config.ResponseTimeout = std::chrono::milliseconds(3000);
    Config.TerminateOnThreadDead = false;
    if (auto const Error = WatchdogClient::self().start(Config)) {
        std::printf("[FAIL] die 子进程客户端启动失败 code=%u\n",
                    static_cast<uint32_t>(*Error));
        return 1;
    }
    for (int Index = 0; Index < 10; ++Index) {
        WatchdogClient::self().heartbeat();
        infra::doSleepFor(20000);
    }
    WatchdogClient::self().checkpoint(500);
    infra::doSleepFor(100000);
    // 模拟游戏进程崩溃: 瞬时硬死(无 WER 对话框/异常上报的时序抖动)
#if defined(_WIN32)
    ::TerminateProcess(::GetCurrentProcess(), 3);
#endif
    std::abort();
}

int runScenarioA(std::string const& WatchdogExePath, std::string const& Dir, SmokeResult& Result) {
    WatchdogClientConfig Config;
    Config.IpcFilePath = Dir + "/smoke.ipc";
    Config.LogFilePath = Dir + "/smoke.log";
    Config.WatchdogExePath = WatchdogExePath;
    Config.HeartbeatTimeout = std::chrono::milliseconds(600);
    Config.ResponseTimeout = std::chrono::milliseconds(2500);
    Config.TerminateOnThreadDead = false;   // 线程死亡判定后不终止本测试进程
    Config.StopHandshakeTimeout = std::chrono::milliseconds(3000);

    if (auto const Error = WatchdogClient::self().start(Config)) {
        check(false, "客户端启动(IPC 创建 + watchdog 拉起)", Result);
        return 1;
    }
    check(WatchdogClient::self().isRunning(), "客户端启动(IPC 创建 + watchdog 拉起)", Result);

    uint64_t const Start = infra::getMonotonicMicroseconds();
    while (infra::getMonotonicMicroseconds() - Start < 400000 &&
           !WatchdogClient::self().isWatchdogMonitoring()) {
        infra::doSleepFor(20000);
    }
    check(WatchdogClient::self().isWatchdogMonitoring(), "watchdog 握手进入 Monitoring", Result);

    // 心跳 500ms + 两个检查点 + 游戏日志直写(与 watchdog 竞争写, 游戏优先)
    for (int Index = 0; Index < 25; ++Index) {
        WatchdogClient::self().heartbeat();
        if (Index == 5) {
            WatchdogClient::self().checkpoint(100);
        }
        if (Index == 12) {
            WatchdogClient::self().checkpoint(101);
        }
        infra::doSleepFor(20000);
    }
    for (int Index = 0; Index < 50; ++Index) {
        WatchdogClient::self().forwardLog(
            30, "2026-12-20 00:00:00.000 [Info][Smoke] 游戏直写行 " + std::to_string(Index));
    }

    // 线程死亡模拟: 停心跳 1.5s(超时 600ms), 进程仍存活 → GameThreadDead;
    // 期间持续直写日志 —— 与 watchdog 的死亡事件日志并发, 压测"游戏优先让行"
    uint64_t const DeadStart = infra::getMonotonicMicroseconds();
    for (int Index = 0; infra::getMonotonicMicroseconds() - DeadStart < 1500000; ++Index) {
        WatchdogClient::self().forwardLog(
            30, "2026-12-20 00:00:00.000 [Info][Smoke] 死亡窗口并发行 " +
                    std::to_string(Index));
        infra::doSleepFor(20000);
    }
    // 恢复心跳 → 判定复位
    for (int Index = 0; Index < 15; ++Index) {
        WatchdogClient::self().heartbeat();
        infra::doSleepFor(20000);
    }

    if (auto const Error = WatchdogClient::self().stop()) {
        check(false, "优雅停止握手", Result);
        return 1;
    }
    check(true, "优雅停止握手", Result);

    // 等 watchdog 收尾落盘
    std::string const LogPath = Config.LogFilePath;
    LogTokenWait Wait{&LogPath, nullptr};
    std::string const TokenDone = "监控结束";
    Wait.Token = &TokenDone;
    waitFor(hasLogToken, &Wait, 5000);

    check(logContains(LogPath, "watchdog 启动"), "共享日志: watchdog 启动记录", Result);
    check(logContains(LogPath, "游戏已连接"), "共享日志: 首帧心跳连接", Result);
    check(logContains(LogPath, "检查点到达"), "共享日志: 检查点事件", Result);
    check(logContains(LogPath, "游戏线程死亡"), "共享日志: 线程死亡判定", Result);
    check(logContains(LogPath, "恢复心跳"), "共享日志: 死亡判定复位", Result);
    check(logContains(LogPath, "优雅停止"), "共享日志: 优雅停止", Result);
    check(logContains(LogPath, "监控结束"), "共享日志: watchdog 收尾", Result);
    check(logContains(LogPath, "[GAME]"), "共享日志: 游戏进程直写(双写)", Result);
    check(logContains(LogPath, "[WATCHDOG]"), "共享日志: watchdog 让行写", Result);
    return 0;
}

int runScenarioB(std::string const& WatchdogExePath, std::string const& Dir, SmokeResult& Result) {
    std::string const Self = infra::getExecutableDirectory() + "/" +
                             infra::appendExecutableSuffix("WatchdogSmokeTest");
    infra::PlatformError PlatformErr;
    auto Child = infra::spawnProcess(Self, {"--die", Dir, WatchdogExePath}, PlatformErr);
    if (!Child) {
        check(false, "崩溃子进程拉起", Result);
        return 1;
    }

    // 主断言: 等 watchdog 落出"游戏进程退出"(证明整条检测/收尾链路);
    // 子进程句柄检查作辅助(死亡可能有 WER/上报延迟).
    std::string const LogPath = Dir + "/smoke_die.log";
    LogTokenWait Wait{&LogPath, nullptr};
    std::string const Token = "游戏进程退出";
    Wait.Token = &Token;
    bool const Detected = waitFor(hasLogToken, &Wait, 15000);
    check(Detected, "watchdog 检测进程退出并落日志", Result);
    if (Detected) {
        check(logContains(LogPath, "崩溃快照已写入"), "崩溃快照(文本)写入", Result);
        check(logContains(LogPath, "接管共享日志"), "watchdog 接管共享日志收尾", Result);
    }

    uint64_t const Start = infra::getMonotonicMicroseconds();
    bool SawExit = false;
    while (infra::getMonotonicMicroseconds() - Start < 5000000) {
        if (!infra::isProcessAlive(*Child)) {
            SawExit = true;
            break;
        }
        infra::doSleepFor(50000);
    }
    check(SawExit, "崩溃子进程已死", Result);
    infra::closeProcessHandle(*Child);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 无缓冲: abort 前也不丢输出
    try {
        // 崩溃子进程: WatchdogSmokeTest --die <工作目录> <watchdog 路径>
        if (argc >= 4 && std::string(argv[1]) == "--die") {
            return runDieChild(argv[3], argv[2]);
        }
        if (argc < 2) {
            std::printf("用法: WatchdogSmokeTest <PictorWatchdog 路径>\n");
            return 2;
        }

        SmokeResult Result;
        // 工作目录放测试可执行文件旁(构建树内): 沙箱/CI 环境对 %TEMP% 可能
        // 拒绝写入, 构建树内恒可写.
        std::string const Dir = infra::getExecutableDirectory() + "/smoke_work_" +
                                std::to_string(infra::getCurrentProcessId());
        std::error_code CreateError;
        std::filesystem::create_directories(Dir, CreateError);
        if (CreateError) {
            std::printf("[FAIL] 无法创建工作目录: %s\n", CreateError.message().c_str());
            return 2;
        }

        runScenarioA(argv[1], Dir, Result);
        runScenarioB(argv[1], Dir, Result);

        std::printf("==== 冒烟结果: %d 通过 / %d 失败 ====\n", Result.Passed, Result.Failed);
        return Result.Failed == 0 ? 0 : 1;
    } catch (std::exception const& Ex) {
        std::printf("[EXCEPTION] %s\n", Ex.what());
        return 99;
    } catch (...) {
        std::printf("[UNKNOWN EXCEPTION]\n");
        return 98;
    }
}
