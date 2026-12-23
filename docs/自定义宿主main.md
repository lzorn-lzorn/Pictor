# 自定义宿主 main

本文档说明宿主可执行文件的 `main` 归谁、初始化流程的两条路径, 以及劫持
`main` 时各系统提供的分阶段初始化 API。

## 1. main 的归属(编译期开关)

与 SDL 的 `SDL_MAIN_HANDLED` 同构, 由两个编译选项控制:

| 选项 | 默认 | 语义 |
| --- | --- | --- |
| `PICTOR_CUSTOM_MAIN` | `OFF` | `OFF`: infra 注入真实 `main`(InfraMain 的 HostMain.cpp), 把使用者的 `main` 改名 `PictorMain` 后转发;`ON`: 宿主改用使用者提供的 `main`(经 `PICTOR_MAIN_SOURCE` 指定源文件), 自动定义 `PICTOR_MAIN_HANDLED`, 不链接 InfraMain |
| `PICTOR_WITH_ENGINE` | `ON` | 编译期控制是否使用引擎:`ON`: 宿主加载 engine.dll, 引擎运行时拉 game.dll;`OFF`: 不构建引擎, 宿主直接加载 game.dll |

使用方 TU 必须先包含 `<infra/launcher/PictorMain.hpp>` 再定义 `main`(宏改名
只影响其后的定义), 且 `main` 必须用 `int main(int argc, char** argv)` 签名。

## 2. 初始化流程(未劫持 main)

### 2.1 路径 A: 使用引擎(`PICTOR_WITH_ENGINE=ON`, 默认)

```
① infra 初始化(InfraDriver.boot, 固定顺序):
     内存分配器 → 日志系统 → watchdog → 任务线程池 → 底层 UI(平台窗口/事件)
     → RHI 渲染器
② 拉起引擎: Engine::initialize —— 调用引擎初始化器(Initializer):
     接入底座 → 注册内置系统(renderer/ui)→ 执行引擎初始化器启动引擎系统
     (子系统依赖图并行执行)→ 初始化完成末段拉起 Game 模块
     (game.dll 的 GameplaySubsystem, 硬依赖 renderer 就绪)
③ 主循环 → Engine::shutdown → InfraDriver.shutdown(逆序)
```

入口链: `main`(infra 注入)→ `PictorMain`(DefaultPictorMain.cpp)→
`infra::RunPictorHost` → `PictorRootEntry`(engine.dll, EngineEntry.cpp)。

### 2.2 路径 B: 不使用引擎(`PICTOR_WITH_ENGINE=OFF`)

```
① infra 初始化(InfraDriver.boot, 同上)
② 未启用引擎: infra 初始化结束之后直接拉起 game ——
     mirfak 渲染服务 → Game 主循环(立即模式 UI, 无 caelum 保留模式树)
③ 逆序关闭
```

入口链相同, 根模块换成 game.dll(shell/RootEntry.cpp)。

## 3. 劫持 main: 各系统的分阶段初始化 API

开发者自持 `main`(`PICTOR_CUSTOM_MAIN=ON`)时, 不必走
`infra::RunPictorHost` 的模块加载流程; 每个底层系统都提供独立、幂等的
"初始化 / 就绪查询 / 关闭"三件套, 可按需组合(例如无窗口工具只需要
内存/日志/任务池):

```cpp
#include <infra/launcher/PictorMain.hpp>
#include <infra/launcher/driver/InfraDriver.hpp>

int main(int argc, char** argv) {
    infra::DriverConfig Config;
    Config.Title        = "MyTool";
    Config.LogFile      = "mytool.log";
    Config.WindowWidth  = 1600;
    Config.WindowHeight = 900;

    infra::InfraDriver Driver;

    // —— 分阶段 infra 初始化(每步幂等; 后置阶段校验前置依赖) ——
    if (!Driver.initializeMemory())                    { return 1; }   // ① 内存分配器
    if (!Driver.initializeLogger(Config))              { return 1; }   // ② 日志系统
    if (!Driver.startWatchdog())                       { return 1; }   // ②.5 watchdog(降级可忽略)
    if (!Driver.initializeTaskPool(Config))            { return 1; }   // ③ 任务线程池
    if (!Driver.initializePlatform(Config))            { return 1; }   // ④ 底层 UI(平台窗口/事件)
    if (!Driver.initializeRhi())                       { return 1; }   // ⑤ RHI 渲染器

    // —— 就绪查询 ——
    //   Driver.isMemoryReady() / isLoggerReady() / isWatchdogRunning() /
    //   isTaskPoolReady() / isPlatformReady() / isRhiReady() / isBooted()

    // —— 自定义生命周期: 拉起引擎 / 游戏, 或仅跑无窗口逻辑 ——
    //   pictor::Engine::self().initialize(EngineConfig{}, Driver);   // 使用引擎
    //   Game.initialize(); ... Driver.pollFrameInput(); ...          // 不使用引擎
    (void)argc; (void)argv;

    // —— 分阶段关闭(逆序; 幂等; 亦可一次性 Driver.shutdown()) ——
    Driver.shutdownRhi();
    Driver.shutdownPlatform();
    Driver.shutdownTaskPool();
    Driver.stopWatchdog();
    Driver.shutdownLogger();
    return 0;
}
```

要点:

* 仓库自建宿主(`PICTOR_CUSTOM_MAIN=ON`)时, 根 CMakeLists 已把 InfraDriver
  静态库链入宿主可执行文件 —— `PICTOR_MAIN_SOURCE` 直接包含
  `<infra/launcher/driver/InfraDriver.hpp>` 即可调用(静态归档只在符号被引用
  时拉入, 不驱动则不增重); 外部经 `add_subdirectory` 静态集成时同理, 自行
  `target_link_libraries(MyApp PRIVATE InfraDriver Infra ...)`;
* 单一所有者约定: 自行驱动 InfraDriver 与经 `infra::RunPictorHost` 加载根
  模块(engine.dll / game.dll 内嵌自己的核心副本)二选一, 不能混用 —— 混用会
  产生双份单例(分配器/日志/RHI/watchdog);
* 全流程 `boot()` 是上述分阶段调用的固定顺序编排(失败即全量逆序回滚),
  未劫持 main 的默认路径用它即可;
* 前置依赖自动校验: `startWatchdog` 要求日志就绪、`initializeRhi` 要求底层
  UI 就绪, 顺序颠倒会经 `std::expected` 报出;
* 就绪查询用于判断"部分初始化"场景(例如 UI 未启动时跳过帧输入泵);
* 每个系统失败只撤销本阶段的半成品, 由调用方决定继续还是逆序关闭。
