// WatchdogMain.cpp — watchdog 进程入口(解析参数 → 注册回调 → 运行监控循环).

#include <infra/launcher/watchdog/Watchdog.hpp>

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::vector<std::string> Args;
    for (int Index = 1; Index < argc; ++Index) {
        Args.emplace_back(argv[Index]);
    }

    pictor::watchdog::WatchdogConfig Config;
    std::string Error;
    if (!pictor::watchdog::parseCommandLine(Args, Config, Error)) {
        std::fprintf(stderr, "[pictor-watchdog] 参数解析失败: %s\n", Error.c_str());
        return 1;
    }

    auto& WatchdogInstance = pictor::watchdog::Watchdog::self();

    // —— 回调注册(生产可在此扩充: 上报/告警/拉起运维脚本等) ——
    WatchdogInstance.callbacks().add(
        pictor::watchdog::ESituation::GameThreadDead,
        [](pictor::watchdog::WatchdogEvent const& Event) {
            pictor::watchdog::Watchdog::self().log().error("[回调] 游戏线程死亡(事件序号 {})",
                                                           Event.Sequence);
        });
    WatchdogInstance.callbacks().add(
        pictor::watchdog::ESituation::ProcessExited,
        [](pictor::watchdog::WatchdogEvent const& Event) {
            pictor::watchdog::Watchdog::self().log().error("[回调] 游戏进程退出(exit_code={})",
                                                           Event.ExitCode);
        });
    WatchdogInstance.callbacks().add(
        pictor::watchdog::ESituation::CheckpointReached,
        [](pictor::watchdog::WatchdogEvent const& Event) {
            pictor::watchdog::Watchdog::self().log().info("[回调] 检查点到达 node={} payload={}",
                                                          Event.NodeId, Event.Payload);
        });

    return WatchdogInstance.run(Config);
}
