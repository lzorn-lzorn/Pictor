# Pictor Watchdog 子系统设计

> 版本 2.0 — C++20 — 跨进程游戏线程监控 / 双写共享日志(游戏优先) / 检查点回调 / 运行时策略
> 实现位置: `src/infra/platform/`(PlatformOs) + `src/infra/launcher/watchdog/`; 测试: `tests/watchdog/`

## 1. 目标与非目标

### 目标

1. **引擎启动时创建 IPC 文件**: 真实磁盘文件 + 内存映射(file-backed shared memory), 双进程按同一路径映射同一物理页。
2. **Infra 启动时拉起 watchdog 进程**: `PictorWatchdog(.exe)` 独立进程, 由 `InfraDriver::boot()` 在日志系统就绪后立即启动(②.5 阶段), 引擎/游戏初始化期间崩溃同样在监控范围内。
3. **两进程写同一份共享日志, 游戏进程优先**: 游戏进程与 watchdog 进程**同时**以追加模式直写 `pictor_watchdog.log`; 冲突时**游戏进程优先**, watchdog 让行并缓冲自己的行 —— **watchdog 的日志永远可以晚一点**; 游戏挂掉后 watchdog 接管收尾, 日志完整保留。
4. **定期双向通信监测游戏线程**: 游戏线程每帧写心跳并回显 watchdog 的 epoch(完整往返); watchdog 每轮递增 epoch 并检查心跳新鲜度、回显新鲜度与进程存活。**没有回应 → 判定挂掉。**
5. **事件 → 回调**: 游戏线程死亡、进程退出、预定检查点节点到达等事件在 **watchdog 进程内**触发已注册回调(游戏死了回调照样执行)。
6. **处置策略运行时可选**: 死亡后"记日志 / 执行回调 / 终止卡死进程 / 写崩溃快照 / 重启游戏"由策略引擎按局面解析, 可在启动参数、INI、运行期命令、代码 resolver 四个层面决定。
7. **跨平台原语封装进 GenericPlatform**: 文件映射/命名事件/进程句柄/系统信息/时间统一收编为 platform 模块的 `PlatformOs` 叶子目标, 引擎与 watchdog 复用同一实现, 不私造平台分支。

### 非目标

- 不做跨机器/远程监控(同主机, 单调时钟同源)。
- 不做 watchdog 逻辑热重载(策略可换, 代码不换)。
- 不做多游戏实例仲裁(仅做"上一实例已死则接管")。
- watchdog 启动失败不阻断引擎启动(监控是尽力而为服务, 降级运行); 共享日志是主进程日志的**镜像**, 其故障绝不回灌引擎日志。

## 2. 总体架构

```
┌────────────────────────────── 主进程 Pictor(.exe) ─────────────────────────────┐
│  InfraDriver::boot()                                                          │
│    ├─ Logger 启动 → WatchdogClient::self().start()                           │
│    │     1) 创建/映射 IPC 文件 (pictor_watchdog.ipc)                          │
│    │     2) 打开共享日志(追加) → 写会话头                                      │
│    │     3) CreateProcess 拉起 PictorWatchdog.exe → 握手                       │
│    │     4) 注册 Logger sink: 每条日志直写共享日志(游戏优先锁协议)              │
│    ├─ pollFrameInput() ──► 每帧 heartbeat(): 时间戳 + 回显 epoch + 唤醒        │
│    ├─ 游戏代码在预定节点: WatchdogClient::self().checkpoint(NodeId, Payload)  │
│    └─ shutdown() ──► flush → 注销 sink → stop(): GracefulStop 握手             │
│                                                                               │
│   ╔══════════════ IPC 文件(内存映射, ≈36 KiB) ═══════════════════════════════╗│
│   ║ IpcHeader(状态/心跳/看门/共享日志锁) · CheckpointRing[1024] ·            ║│
│   ║ CommandRing[64]                                                          ║│
│   ╚═════════════════════════════════════════════════════════════════════════╝│
│                     ┌───────────────────────┐                                 │
│                     │ pictor_watchdog.log   │◄── 游戏直写(优先) + watchdog 让行写│
│                     └───────────────────────┘                                 │
└───────────────────────────────────────────────────────────────────────────────┘
                                      ▲ 命名事件唤醒 / 进程句柄
┌───────────────────────────── watchdog 进程 PictorWatchdog.exe ────────────────┐
│  Watchdog::run() 监控主循环                                                    │
│    ├─ 进程存活探测: WaitForSingleObject(hGame, 0) → 退出码                      │
│    ├─ 心跳判定:   LastHeartbeatUs + Timeout < now  → GameThreadDead            │
│    ├─ 回应判定:   EchoedEpoch 停更超过 ResponseTimeout → GameThreadDead(无回应) │
│    ├─ 消费 CheckpointRing → 节点回调 / 策略                                      │
│    ├─ 消费 CommandRing    → 运行期策略更新 / 心跳超时调整                        │
│    └─ 共享日志让行写: 游戏在写就缓冲, 空闲窗口单批落盘, 死亡后接管收尾             │
│  策略引擎 resolve(局面) → 动作集: Log / FireCallbacks / TerminateGameProcess / │
│  WriteCrashSnapshot(文本 + Win32 全量 minidump) / RestartGame / ExitWatchdog    │
│  回调注册表: onGameThreadDead / onProcessExited / onCheckpoint(NodeId) / ...   │
└───────────────────────────────────────────────────────────────────────────────┘
```

## 3. IPC 文件布局

路径默认 `可执行文件目录/pictor_watchdog.ipc`(`WatchdogClientConfig::IpcFilePath` 可覆盖)。布局在 `launcher/watchdog/IpcLayout.hpp`, 双进程编译同一份头, `static_assert` 锁死尺寸, 总大小 ≈36 KiB:

| 区域 | 说明 |
|---|---|
| `IpcHeader` | 魔数/协议版本(v2)/游戏 PID、TID、状态、BootId; 心跳单元; 看门单元; 共享日志锁; 检查点环控制; 命令环控制 |
| `HeartbeatCell` | `Sequence`(每帧+1, 发布标记)、`TimestampUs`(单调微秒)、`EchoedEpoch`(回显 watchdog 轮次) |
| `WatchdogCell` | `Epoch`(每轮+1)、`LastCheckUs`、`WatchdogPid`、`WatchdogState` |
| `LogLockCell` | 共享日志锁(见 §4) |
| `CheckpointRing` | 1024 × 32 B, SPSC + drop-oldest; 写者=游戏线程, 读者=watchdog |
| `CommandRing` | 64 × 32 B; `SetStrategy` / `ChangeHeartbeatTimeout` 运行期命令 |

**环协议**: 每个环恰好一个写线程; 写者先写负载、最后 `Sequence.store(release)` 发布; 读者 acquire 读序号、拷负载、复读序号校验撕裂; 溢出覆盖最旧并计数。

**接管语义**: `GameBootId` 每次创建/接管 +1 —— 新会话重建区域, 旧 watchdog 检测到换代即退出; 新 watchdog 检测 `Owner==Watchdog` 残留即复位。

## 4. 共享日志双写与"游戏优先"协议(核心)

### 4.1 模型

两个进程各自持有 `pictor_watchdog.log` 的追加句柄:

- **游戏侧**: `InfraDriver` 注册的 Logger sink → `WatchdogClient::forwardLog` → 每条已格式化日志以 `[GAME] ` 前缀直写共享文件;
- **watchdog 侧**: `WatchdogLog` 写 `[WATCHDOG]` 段。

写入互斥由 IPC 内的 `LogLockCell` 实现, 冲突时**游戏进程绝对优先**:

```
LogLockCell {
    Owner{Free|Game|Watchdog};   // 当前持锁方
    GamePending;                 // 游戏宣告写意图(优先指示)
    GameWriteCount / GameLastWriteUs / GameForceReclaims;
    WatchdogWriteCount / WatchdogDeferredCount;   // watchdog 批次与让行计数(诊断)
}
```

### 4.2 游戏侧(优先级最高)

```
forwardLog:
  1. GamePending = 1                          // 宣告意图 → watchdog 从此让行
  2. CAS(Owner, Free → Game) 循环获取          // 正常只需等 watchdog 当前一个批次(微秒级)
     超时 50ms 未获得 → 强抢 Owner = Game       // watchdog 卡死也不阻塞游戏(优先级铁律)
  3. 写单行(单次 write, 原子落于文件尾)
  4. 更新统计 → Owner = Free → GamePending = 0
  5. 锁外节流刷新: 每 8 行或每 50ms flush       // 崩溃最多丢最后 ~50ms; 已进 OS 缓存的行进程崩溃不丢
```

### 4.3 watchdog 侧(让行, 日志永远可以晚一点)

```
writeLine / flushIfIdle:
  让行条件(满足任一即放弃获取, 自己的行进内存缓冲):
    * GamePending != 0          游戏宣告了意图
    * Owner == Game             游戏正在写
    * 距游戏上次写完 < 50ms     宽限期, 避免打扰繁忙的游戏
  获取条件: 空闲窗口内 CAS(Owner, Free → Watchdog)
  写出规则: 单批 ≤ 64 KiB, 锁内绝不 fsync(fsync 放锁外, 不占游戏时间)
  逃生舱(保证不饿死): 缓冲滞留 > 1s 或 > 256 KiB → 忽略意图与宽限强制抢一次批
                        (游戏至多等一个批次)
```

### 4.4 崩溃与接管

| 场景 | 处理 |
|---|---|
| 游戏崩溃(进程退出) | watchdog 检测 `ProcessExited` → 复位锁残留(`resetLogLockAfterGameDeath`)→ 无竞争直写缓冲 → 写接管标记 → 落盘收尾 |
| 游戏死锁(线程死亡) | `GameThreadDead` 策略: 快照 + minidump + (可选)终止进程 → 同上接管 |
| watchdog 崩溃 | 游戏侧 50ms 强抢兜底(计数 `GameForceReclaims`); 新 watchdog 启动复位 `Owner==Watchdog` 残留 |
| 游戏崩溃时正持锁写一半 | 末行可能不完整 —— 接管标记提示人工核对 |

### 4.5 实测(冒烟测试 + 真实引擎)

- 冒烟测试: `游戏写 125 行 / watchdog 写 7 批 / 让行 14 次 / 游戏强抢 0 次` —— 游戏从未被阻塞超时, watchdog 依约让行;
- 真实引擎(8 秒运行后强杀): `游戏写 20 行 / watchdog 写 6 批 / 让行 40 次 / 游戏强抢 0 次`, 强杀后 18 行 `[GAME]` 引擎日志完整留存, watchdog 检测进程退出并写崩溃快照收尾。

## 5. 通信协议与生命周期

### 5.1 启动时序

```
主进程                                    watchdog
  1) createSharedFileMapping + placement-new 区域
  2) 写 Magic/Version/Pid/Tid, GameState=Starting, BootId++
  3) 打开共享日志 → 写 [GAME] 会话头
  4) createNamedEvent("PictorWatchdog.Wake.<pid>")
  5) spawnProcess(PictorWatchdog.exe --ipc --log --event
       --timeout-ms --response-ms --policy-dead --policy-exit
       --terminate-allowed --restart-cmd ...)
  6) 握手: 轮询 WatchdogState==Monitoring(≤1.5s, 超时仅降级)
  7) 首帧 heartbeat → GameState=Running
                                          │ 打开映射 → 校验魔数/版本
                                          │ 打开事件/进程句柄
                                          │ 绑定锁单元后打开共享日志
                                          │ 应用 --policy-*/INI → Monitoring
```

### 5.2 心跳 / 往返回应

游戏线程每帧(`InfraDriver::pollFrameInput`)`heartbeat()`: 写时间戳 → 回写观测到的 `Watchdog.Epoch` 到 `EchoedEpoch` → `Sequence++` 发布 → `SetEvent` 唤醒。watchdog 每轮 `Epoch++`。回显证明游戏真的在**读** watchdog 输出并**回应**(完整往返)。

### 5.3 死亡判定(三层)

| 判定 | 条件 | 局面 |
|---|---|---|
| 进程退出 | 进程句柄 signaled | `ProcessExited`(立刻生效, 携带退出码) |
| 游戏线程死亡(卡死) | 进程活着但心跳停更 > `HeartbeatTimeout`(默认 5s) | `GameThreadDead` |
| 无回应 | `EchoedEpoch` 停更 > `ResponseTimeout`(默认 15s) | `GameThreadDead`(Payload 标记) |

死亡判定单次沿触发; 心跳恢复后复位(可再次触发)。

### 5.4 优雅关闭

`InfraDriver::shutdown()`: flush 日志 → 注销 sink → `stop()`: `GameState=GracefulStop` + 唤醒 → 等待确认(≤500ms)→ 互斥收口游戏侧日志句柄。watchdog: 局面 `GracefulStop`(默认 `Log + ExitWatchdog`)→ 排空检查点 → 锁统计 → 落盘退出 0。

### 5.5 检查点节点

游戏在预定节点调用 `checkpoint(NodeId, Payload)`(节点号游戏自定义); watchdog 侧 `callbacks().addCheckpoint(NodeId, cb)` 注册回调; 配置 INI `[checkpoints] 100=LevelLoaded` 为节点起名。

## 6. 回调注册表(watchdog 进程侧)

`WatchdogCallbacks`: `add(ESituation, cb)` / `addCheckpoint(NodeId, cb)` / `addAny(cb)`, token 反注册; `dispatch` 先取快照按注册序执行, **单个回调异常被捕获并记入 watchdog 日志**, 绝不拖垮监控循环。回调运行于 watchdog 主线程 —— 应轻量。`WatchdogEvent` 携带局面、事件序号、节点号、载荷、退出码、末次心跳序号、错过轮数、挂钟时间。

## 7. 策略引擎(运行时可选处置)

```cpp
enum class ESituation { WatchdogStarted, GameConnected, CheckpointReached,
                        GameThreadDead, ProcessExited, GracefulStop,
                        IpcCorrupted, CheckpointOverflow };
enum class EAction : uint32_t {
    Log = 1<<0, FireCallbacks = 1<<1, TerminateGameProcess = 1<<2,
    RestartGame = 1<<3, WriteCrashSnapshot = 1<<4, ExitWatchdog = 1<<5 };
```

四层决策(后层覆盖前层):

1. **内建默认表**(编译期): `GameThreadDead → Log|FireCallbacks|WriteCrashSnapshot|Terminate|Restart`; `ProcessExited → Log|FireCallbacks|WriteCrashSnapshot|Restart`; `CheckpointReached → Log|FireCallbacks`; `GracefulStop → Log|ExitWatchdog`;
2. **启动参数/INI**(`--policy-dead=<mask>` 等, `[policy]` 节);
3. **运行期命令**: 主进程 `setStrategy(局面, 掩码)` 经命令环下发;
4. **代码 resolver**: `policy().setResolver(...)` 最高优先 —— "根据不同的情况选择不同的策略, 运行时决定"的最终落点。

动作执行器(终止/重启按配置裁剪): `WriteCrashSnapshot` 写文本快照(进程/心跳/回显/锁统计/最近检查点)+ **Win32 全量 minidump**(dbghelp 动态加载, 卡死进程终止前留下可调试转储; POSIX 仅文本); `TerminateGameProcess`/`RestartGame` 依 `--terminate-allowed`/`--restart-cmd` 执行; 被 watchdog 终止的进程不再重复快照。

## 8. GenericPlatform 封装(跨平台)

文件/进程/事件等跨平台操作统一收编进 platform 模块的新叶子目标 **`PlatformOs`**(`src/infra/platform/`), **不链接 Infra / SDL / 字体** —— watchdog 独立进程只链接它, 引擎经 `GenericPlatform` 复用同一实现:

| 头文件 | 能力 |
|---|---|
| `ipc/SharedFileMapping.hpp` | 文件映射: 创建(OPEN_ALWAYS 语义)/打开(尺寸校验)/关闭; 错误经 `PlatformError`(EStatus+文本) |
| `ipc/NamedEvent.hpp` | 命名唤醒事件: 创建/打开/唤醒/带超时等待 |
| `process/ProcessHandle.hpp` | 进程: 拉起(argv/原始命令行)/打开/存活/退出码/终止/pid 探测/minidump |
| `system/SystemInfo.hpp` | 进程/线程 id、可执行文件目录、原始命令行、临时目录、可执行文件后缀 |
| `time/Time.hpp`(原 PlatformCore 成员并入) | 单调/墙上时钟、精确睡眠、CPU 时间、cycle counter |

**平台差异**:

| 能力 | Win32 | Linux/Android | Apple |
|---|---|---|---|
| 映射文件 | CreateFileW/CreateFileMappingW/MapViewOfFile | open/ftruncate/mmap(MAP_SHARED) | 同 POSIX |
| 命名事件 | 命名自动重置事件 | sem_open/sem_post/sem_timedwait | 退化 10ms 轮询(无 sem_timedwait) |
| 存活/退出码 | WaitForSingleObject/GetExitCodeProcess | waitpid(仅亲生子进程)/kill(pid,0) | 同 POSIX |
| 崩溃转储 | 全量 minidump(dbghelp 动态加载) | 文本快照 | 文本快照 |
| 重启 | CreateProcessW 原始命令行 | 简易空格分词 | 同 POSIX |
| 可执行文件目录 | GetModuleFileNameW | /proc/self/exe | _NSGetExecutablePath |

## 9. 集成点(对现有代码的最小改动)

| 文件 | 改动 |
|---|---|
| `src/infra/platform/CMakeLists.txt` | 新增 `PlatformOs` 目标(时间原语并入); `PlatformCore` 链接它 |
| `src/infra/platform/ipc|process|system|detail/` | 新增 PlatformOs 头与 Win32/POSIX 实现 |
| `src/infra/launcher/` | 启动模块聚合: host / watchdog / driver 三件套 |
| `src/infra/launcher/watchdog/` | 新模块: IpcLayout / Protocol / Client / Log / Callbacks / Policy / Config / Watchdog / Main + CMake |
| `src/infra/CMakeLists.txt` | `add_subdirectory(launcher)`(后置于 platform) |
| `src/infra/launcher/driver/CMakeLists.txt` | `InfraDriver` 链接 `InfraWatchdogClient` |
| `src/infra/launcher/driver/InfraDriver.hpp/.cpp` | boot ②.5 启动 + sink 注册; pollFrameInput 每帧心跳; shutdown 优雅握手 |
| 根 `CMakeLists.txt` | POST_BUILD 拷贝 `PictorWatchdog` 到宿主旁 |
| `tests/watchdog/` | `WatchdogSmokeTest`(EXCLUDE_FROM_ALL, PICTOR_BUILD_TESTS=ON, ctest 注册) |

路径 A(engine.dll 根)与路径 B(game.dll 根)**同一份代码覆盖**: 接线在 `InfraDriver`, 两个路径都内嵌它; 两条路径均已构建验证。

## 10. C++20 与代码约束

- watchdog 模块与 PlatformOs 钉死 `/std:c++20`(`CXX_STANDARD 20`), 只使用 C++20 特性; 客户端可在引擎 C++23 工具链下编译;
- 遵守 `docs/devnote.md`: 类型/成员大驼峰(无尾下划线)、函数小驼峰、`const` 在类型右侧、`uint32_t`/`size_t` 不带 `std::`、E-/I- 前缀枚举与接口、命名空间 `pictor::watchdog` / `infra`;
- 失败语义: 客户端 API 返回 `std::optional<EWatchdogError>` 绝不抛出; watchdog 内部失败只记日志不崩溃(监控者必须活得最久);
- 工具链要求: MSVC VS2022 17.x+ / GCC 13+ / Clang 17+(std::format + chrono 时区格式化)。

## 11. 性能预算

- 心跳: 3 次原子写 + 1 次 `SetEvent`(≈1µs/帧), 可忽略;
- 游戏日志直写: 锁协议 2 次 CAS/原子 + 单次文件写(≈µs 级); flush 每 8 行或 50ms(锁外);
- watchdog 日志: 空闲窗口批写 ≤64 KiB; 锁内绝不 fsync —— 对游戏的影响被锁协议上限(单批)约束;
- 检查点: 32 B 槽位, 一次负载写 + 一次发布写;
- watchdog 空闲 CPU: Win32 事件阻塞等待; POSIX 轮询(10ms)。

## 12. 故障演练矩阵(验收, 已实测)

| 场景 | 预期 | 实测 |
|---|---|---|
| 正常退出(关窗) | 共享日志收尾、GracefulStop、退出 0, 无快照 | ✓(冒烟) |
| 游戏主循环死锁 | ≤5s+1 轮 `GameThreadDead`: 日志+回调+快照+minidump+终止卡死进程 | ✓(冒烟, 终止禁用配置下验证判定/快照/复位) |
| 游戏进程崩溃(强杀) | 立刻 `ProcessExited`: 日志+回调+快照, 接管共享日志收尾, [GAME] 行完整留存 | ✓(冒烟 + 真实引擎) |
| 检查点节点到达 | watchdog 日志出现节点名, 按节点回调执行 | ✓(冒烟) |
| 两进程并发写日志 | 游戏 125 行直写, watchdog 让行 14 次, 游戏强抢 0 次 | ✓(冒烟) |
| 真实引擎 8s 运行 | watchdog 拉起+心跳连接+引擎日志镜像+死亡接管 | ✓(SDL3+Vulkan 环境实测) |
| watchdog 被杀 | 主进程照常写映射; `start()` 可重拉 | 设计保证 |

## 13. 使用示例

```cpp
// 游戏侧(预定节点打点)
#include <infra/launcher/watchdog/WatchdogClient.hpp>
namespace MyNodes { inline constexpr uint32_t LevelLoaded = 100; }
pictor::watchdog::WatchdogClient::self().checkpoint(MyNodes::LevelLoaded);

// 运行期切换策略(如进入"不自动重启"的调试模式)
pictor::watchdog::WatchdogClient::self().setStrategy(
    pictor::watchdog::ESituation::ProcessExited,
    uint32_t(pictor::watchdog::EAction::Log) |
    uint32_t(pictor::watchdog::EAction::FireCallbacks) |
    uint32_t(pictor::watchdog::EAction::WriteCrashSnapshot));

// watchdog 侧(WatchdogMain.cpp 注册回调)
pictor::watchdog::Watchdog::self().callbacks().addCheckpoint(
    MyNodes::LevelLoaded, [](pictor::watchdog::WatchdogEvent const& E) { /* ... */ });
```

可选 `pictor_watchdog.ini`(放 exe 旁自动生效):

```ini
[general]
heartbeat_timeout_ms=5000
response_timeout_ms=15000
terminate_allowed=true
restart_allowed=false
restart_command=Pictor.exe
[policy]
game_thread_dead=log,fire_callbacks,crash_snapshot,terminate,restart
process_exited=log,fire_callbacks,crash_snapshot,restart
checkpoint=log,fire_callbacks
graceful_stop=log,exit
[checkpoints]
100=LevelLoaded
```

## 14. 构建与验证

```powershell
cmake -S . -B build/msvc-debug -DPICTOR_BUILD_TESTS=ON   # 测试开关
cmake --build build/msvc-debug --target Pictor WatchdogSmokeTest
ctest --test-dir build/msvc-debug -R WatchdogSmokeTest   # 16 项断言
# 产物: build/msvc-debug/bin/Pictor.exe | Engine.dll | Game.dll | PictorWatchdog.exe
# 运行 Pictor.exe 后同目录出现 pictor_watchdog.ipc / pictor_watchdog.log / watchdog_crash_*.txt(.dmp)
```
