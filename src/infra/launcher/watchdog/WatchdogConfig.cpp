// WatchdogConfig.cpp — watchdog 启动参数与可选 INI 配置解析.

#include <infra/launcher/watchdog/WatchdogConfig.hpp>

#include <cstdlib>
#include <fstream>
#include <optional>
#include <utility>

namespace pictor::watchdog {
namespace {

std::string trim(std::string_view Text) {
    size_t Begin = 0;
    size_t End = Text.size();
    while (Begin < End && (Text[Begin] == ' ' || Text[Begin] == '\t')) {
        ++Begin;
    }
    while (End > Begin && (Text[End - 1] == ' ' || Text[End - 1] == '\t' ||
                           Text[End - 1] == '\r')) {
        --End;
    }
    return std::string(Text.substr(Begin, End - Begin));
}

bool parseBool(std::string const& Value, bool Default) {
    if (Value == "1" || Value == "true" || Value == "yes" || Value == "on") {
        return true;
    }
    if (Value == "0" || Value == "false" || Value == "no" || Value == "off") {
        return false;
    }
    return Default;
}

uint32_t parseUint(std::string const& Value, uint32_t Default) {
    char* End = nullptr;
    unsigned long const Parsed = std::strtoul(Value.c_str(), &End, 0);
    return End && *End == '\0' ? static_cast<uint32_t>(Parsed) : Default;
}

} // namespace

std::string WatchdogConfig::checkpointName(uint32_t NodeId) const {
    auto const It = CheckpointNames.find(NodeId);
    if (It != CheckpointNames.end()) {
        return It->second;
    }
    return "Node#" + std::to_string(NodeId);
}

ActionMask parseActionMask(std::string_view Text) {
    ActionMask Mask = 0;
    size_t Start = 0;
    while (Start <= Text.size()) {
        size_t const End = Text.find(',', Start);
        std::string_view const Token = Text.substr(
            Start, End == std::string_view::npos ? std::string_view::npos : End - Start);
        std::string const Name = trim(Token);
        if (Name == "log") {
            Mask |= static_cast<uint32_t>(EAction::Log);
        } else if (Name == "fire_callbacks" || Name == "callbacks") {
            Mask |= static_cast<uint32_t>(EAction::FireCallbacks);
        } else if (Name == "terminate") {
            Mask |= static_cast<uint32_t>(EAction::TerminateGameProcess);
        } else if (Name == "restart") {
            Mask |= static_cast<uint32_t>(EAction::RestartGame);
        } else if (Name == "crash_snapshot" || Name == "snapshot") {
            Mask |= static_cast<uint32_t>(EAction::WriteCrashSnapshot);
        } else if (Name == "exit") {
            Mask |= static_cast<uint32_t>(EAction::ExitWatchdog);
        }
        if (End == std::string_view::npos) {
            break;
        }
        Start = End + 1;
    }
    return Mask;
}

bool loadIniFile(std::string const& Path, WatchdogConfig& Out, std::string& OutError) {
    std::ifstream File(Path);
    if (!File) {
        OutError = "INI 配置文件无法打开: " + Path;
        return false;
    }
    std::string Section;
    for (std::string Line; std::getline(File, Line);) {
        Line = trim(Line);
        if (Line.empty() || Line[0] == '#' || Line[0] == ';') {
            continue;
        }
        if (Line.front() == '[' && Line.back() == ']') {
            Section = Line.substr(1, Line.size() - 2);
            continue;
        }
        size_t const Pos = Line.find('=');
        if (Pos == std::string::npos) {
            continue;
        }
        std::string const Key = trim(Line.substr(0, Pos));
        std::string const Value = trim(Line.substr(Pos + 1));
        if (Section == "general") {
            if (Key == "heartbeat_timeout_ms") {
                Out.HeartbeatTimeoutMs = parseUint(Value, Out.HeartbeatTimeoutMs);
            } else if (Key == "response_timeout_ms") {
                Out.ResponseTimeoutMs = parseUint(Value, Out.ResponseTimeoutMs);
            } else if (Key == "check_interval_ms") {
                Out.CheckIntervalMs = parseUint(Value, Out.CheckIntervalMs);
            } else if (Key == "terminate_allowed") {
                Out.TerminateAllowed = parseBool(Value, Out.TerminateAllowed);
            } else if (Key == "restart_allowed") {
                Out.RestartAllowed = parseBool(Value, Out.RestartAllowed);
            } else if (Key == "restart_command") {
                Out.RestartCommandLine = Value;
            } else if (Key == "log_file") {
                Out.LogFilePath = Value;
            }
        } else if (Section == "policy") {
            if (Key == "game_thread_dead") {
                Out.PolicyMasks[ESituation::GameThreadDead] = parseActionMask(Value);
            } else if (Key == "process_exited") {
                Out.PolicyMasks[ESituation::ProcessExited] = parseActionMask(Value);
            } else if (Key == "checkpoint") {
                Out.PolicyMasks[ESituation::CheckpointReached] = parseActionMask(Value);
            } else if (Key == "graceful_stop") {
                Out.PolicyMasks[ESituation::GracefulStop] = parseActionMask(Value);
            }
        } else if (Section == "checkpoints") {
            Out.CheckpointNames[parseUint(Key, 0)] = Value;
        }
    }
    return true;
}

bool parseCommandLine(std::vector<std::string> const& Args, WatchdogConfig& Out,
                      std::string& OutError) {
    auto Fail = [&OutError](std::string Message) {
        OutError = std::move(Message);
        return false;
    };

    // 第一遍: --config(INI 先加载, 命令行后覆盖)
    std::string ConfigPath;
    for (size_t Index = 0; Index < Args.size(); ++Index) {
        if (Args[Index] == "--config" && Index + 1 < Args.size()) {
            ConfigPath = Args[Index + 1];
        }
    }
    if (!ConfigPath.empty() && !loadIniFile(ConfigPath, Out, OutError)) {
        return false;
    }

    auto Next = [&](size_t Index, char const* Name) -> std::optional<std::string> {
        if (Index + 1 < Args.size()) {
            return Args[Index + 1];
        }
        OutError = std::string("缺少参数值: ") + Name;
        return std::nullopt;
    };

    for (size_t Index = 0; Index < Args.size(); ++Index) {
        std::string const& Arg = Args[Index];
        if (Arg == "--ipc") {
            auto const Value = Next(Index, "--ipc");
            if (!Value) {
                return false;
            }
            Out.IpcFilePath = *Value;
            ++Index;
        } else if (Arg == "--log") {
            auto const Value = Next(Index, "--log");
            if (!Value) {
                return false;
            }
            Out.LogFilePath = *Value;
            ++Index;
        } else if (Arg == "--event") {
            auto const Value = Next(Index, "--event");
            if (!Value) {
                return false;
            }
            Out.EventName = *Value;
            ++Index;
        } else if (Arg == "--timeout-ms") {
            auto const Value = Next(Index, "--timeout-ms");
            if (!Value) {
                return false;
            }
            Out.HeartbeatTimeoutMs = parseUint(*Value, Out.HeartbeatTimeoutMs);
            ++Index;
        } else if (Arg == "--response-ms") {
            auto const Value = Next(Index, "--response-ms");
            if (!Value) {
                return false;
            }
            Out.ResponseTimeoutMs = parseUint(*Value, Out.ResponseTimeoutMs);
            ++Index;
        } else if (Arg == "--interval-ms") {
            auto const Value = Next(Index, "--interval-ms");
            if (!Value) {
                return false;
            }
            Out.CheckIntervalMs = parseUint(*Value, Out.CheckIntervalMs);
            ++Index;
        } else if (Arg == "--policy-dead") {
            auto const Value = Next(Index, "--policy-dead");
            if (!Value) {
                return false;
            }
            Out.PolicyMasks[ESituation::GameThreadDead] = parseUint(*Value, 0);
            ++Index;
        } else if (Arg == "--policy-exit") {
            auto const Value = Next(Index, "--policy-exit");
            if (!Value) {
                return false;
            }
            Out.PolicyMasks[ESituation::ProcessExited] = parseUint(*Value, 0);
            ++Index;
        } else if (Arg == "--policy-checkpoint") {
            auto const Value = Next(Index, "--policy-checkpoint");
            if (!Value) {
                return false;
            }
            Out.PolicyMasks[ESituation::CheckpointReached] = parseUint(*Value, 0);
            ++Index;
        } else if (Arg == "--policy-graceful") {
            auto const Value = Next(Index, "--policy-graceful");
            if (!Value) {
                return false;
            }
            Out.PolicyMasks[ESituation::GracefulStop] = parseUint(*Value, 0);
            ++Index;
        } else if (Arg == "--restart-cmd") {
            auto const Value = Next(Index, "--restart-cmd");
            if (!Value) {
                return false;
            }
            Out.RestartCommandLine = *Value;
            ++Index;
        } else if (Arg == "--terminate-allowed") {
            auto const Value = Next(Index, "--terminate-allowed");
            if (!Value) {
                return false;
            }
            Out.TerminateAllowed = parseBool(*Value, Out.TerminateAllowed);
            ++Index;
        } else if (Arg == "--restart-allowed") {
            auto const Value = Next(Index, "--restart-allowed");
            if (!Value) {
                return false;
            }
            Out.RestartAllowed = parseBool(*Value, Out.RestartAllowed);
            ++Index;
        } else if (Arg == "--config") {
            if (Index + 1 >= Args.size()) {
                return Fail("缺少参数值: --config");
            }
            ++Index;   // 已在第一遍处理
        } else {
            return Fail("未知参数: " + Arg);
        }
    }
    if (Out.IpcFilePath.empty()) {
        return Fail("缺少 --ipc <IPC 文件路径>");
    }
    return true;
}

} // namespace pictor::watchdog
