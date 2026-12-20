# TODO — 跨平台未验证事项(watchdog 子系统)

> 以下条目为 watchdog 子系统(v2)与 GenericPlatform(PlatformOs)中**尚未在目标平台
> 编译/运行验证**的部分。当前已验证范围: Windows + MSVC 14.51(Ninja, /std:c++20),
> 冒烟测试 16/16 通过, 真实引擎(SDL3 + Vulkan)强杀接管验证通过。
> 每条以 `[ ]` 开头, 完成后改 `[x]` 并注明验证平台/工具链。

## GenericPlatform — PlatformOs 叶子目标

- [ ] `ipc/SharedFileMappingPosix.cpp` — Linux/Android/macOS 未编译验证:
      open(O_RDWR|O_CREAT) + ftruncate + mmap(MAP_SHARED) 路径; 旧版本残留文件的
      `openSharedFileMapping` 尺寸校验(InvalidArgument 分支)。
- [ ] `ipc/NamedEventPosix.cpp` — Linux 的 sem_open/sem_post/sem_timedwait 路径未验证:
      命名信号量 EEXIST 接管重建、sem_unlink 生命周期(崩溃残留清理)、
      sem_timedwait 的自动重置消费语义。
- [ ] `ipc/NamedEventPosix.cpp` — Apple 无 sem_timedwait, 句柄恒无效 → watchdog 退化
      为 10ms 轮询: 轮询周期的检查延迟与空闲 CPU 占用未实测; 是否值得引入
      dispatch_semaphore 之外的跨进程替代(如 posix 消息队列/管道)待评估。
- [ ] `process/ProcessHandlePosix.cpp` — fork/execv 拉起路径未验证; POSIX 退出码
      仅亲生子进程可得(waitpid)的限制未实测 —— watchdog 检测非亲生孩子(引擎)的
      退出码将恒为 -1(与 Windows 行为不一致, 文档已注明)。
- [ ] `process/ProcessHandlePosix.cpp` — `spawnProcessCommandLine` 简易空格分词
      未实测; 已知不支持含空格参数路径(重启命令行含空格时行为未定义), 需决定
      是否改为 shell 包装或引号解析。
- [ ] `system/SystemInfoPosix.cpp` — /proc/self/exe、/proc/self/cmdline 读取未验证
      (Android 上 /proc 布局可能不同)。
- [ ] `system/SystemInfoPosix.cpp` — **Apple 的 `getProcessCommandLine` 是占位实现**
      (返回 `可执行目录/pictor`, 不真实): 需用 _NSGetArgv/进程信息 API 补真实实现,
      否则 Apple 上"死亡后原样重启"会得到错误命令行。
- [ ] `system/SystemInfoPosix.cpp` — Apple `_NSGetExecutablePath`(可能返回相对路径,
      需 realpath 归一化)与 `pthread_threadid_np` 未编译验证。
- [ ] `time/TimeLinux.cpp` / `time/TimeApple.cpp` — 移入 PlatformOs 后未在对应平台
      编译验证(TimeApple 文件头注释亦声明未验证); doSleepUntil 在挂起/信号下的
      语义(头文件约定"挂起期间可能停走")未实测。
- [ ] PlatformOs / InfraWatchdogClient / PictorWatchdog 钉死 C++20, 仅 MSVC 14.51
      `/std:c++20` 编译过: GCC 13+ / Clang 17+ 未验证 —— 关键依赖
      `std::format` + `std::chrono::zoned_time` 时区格式化(WatchdogLog.hpp /
      Watchdog.cpp)。
- [ ] 非 x64(如 ARM64 Linux/Apple Silicon)上 `std::atomic` 驻留内存映射的无锁
      假设未验证(IpcLayout.hpp 的前提: 32/64 位原子无锁)。

## watchdog 模块(跨平台行为)

- [ ] `PictorWatchdog` / `InfraWatchdogClient` / `WatchdogSmokeTest` 在 Linux/macOS
      未构建; 冒烟测试仅 Windows 实测(16/16)。
- [ ] 双写锁协议(`IpcLayout.hpp` LogLockCell)在多核竞争下仅 Windows 验证
      (游戏写 125 行 / 让行 14 次 / 强抢 0 次); POSIX 上游戏侧 `std::this_thread::yield`
      自旋行为与 watchdog 逃生舱(1s/256KiB 强抢)时序未验证。
- [ ] 冒烟测试中"游戏线程恢复心跳 → 判定复位"路径已验证, 但"死亡 → 终止卡死进程
      → 重启游戏(RestartGame)"策略在真实引擎上未端到端验证(仅按配置裁剪了掩码)。
- [ ] 崩溃快照: Win32 全量 minidump(dbghelp 动态加载)已实测落盘; POSIX 文本快照
      降级路径未在目标平台跑过。

## 引擎集成

- [ ] 路径 B(PICTOR_WITH_ENGINE=OFF, game.dll 作根模块)仅在 Windows 编译通过,
      未运行验证(接线在 InfraDriver, 理论同路径 A)。
- [ ] macOS/Linux 整机构建(engine.dll + game.dll + InfraDriver 接线)未做;
      真实引擎的 watchdog 生命周期只在 Windows(SDL3 + Vulkan)实测。
- [ ] `InfraDriver` 的 sink 转发在"日志洪泛"下的行为(游戏写压力 → watchdog 让行
      → 1s 逃生舱)仅在冒烟中近似覆盖, 未做真实引擎的洪泛压测。

## 模块体系重构 + 单一分配器(Windows 已验证, macOS/Linux 未验证)

> 来源: 引擎模块化重构(Engine.dll/Game.dll 拆分)、入口迁移 InfraDriver、
> "进程内单一分配器"修复(跨 DLL 的 operator new/delete 不一致)。
> 当前已验证范围: Windows + MSVC 14.51(Ninja), Debug/Release × 路径 A/B 四棵
> 构建树全部通过, 路径 A/B 运行冒烟正常。非 Windows 分支均**未编译/运行验证**。

### 单一分配器(operator new/delete 跨动态库)

- [ ] **Linux**: `PICTOR_ALLOC_API`(default 可见性)标注的 `operator new/delete`
      是否进入 `libEngine.so` 动态符号表 —— `nm -D -C libEngine.so | grep -E 'operator (new|delete)'`。
- [ ] **Linux**: `libGame.so` 是否以 `DT_NEEDED` 链接 `libEngine.so` 且顺序在
      `libstdc++` 之前 —— `readelf -d libGame.so | grep NEEDED`; 确认 `operator new`
      引用被记录为**未版本化**(否则会绑定到 `GLIBCXX_3.4` 版本符号、绕过 Engine)。
- [ ] **Linux**: `-Bsymbolic-functions`(engine/CMakeLists.txt)是否生效、是否与
      libstdc++ 的版本化 operator new 产生交互; 反例场景: 加载其它 `RTLD_GLOBAL`
      库后 Engine 内部 `new` 是否仍绑定自身实现。
- [ ] **macOS**: `libGame.dylib` 的 `operator new` 是否经两级命名空间确定性绑定
      `libEngine.dylib` —— `nm -m libEngine.dylib`(或 `dyld_info`)确认导出与来源。
- [ ] **Windows 非 x64 / Clang-cl**: `/EXPORT:` 修饰名列表仅覆盖 MSVC x64(修饰名
      取自 StandardNewDelete.cpp.obj); x86 / ARM64 / Clang-cl 的修饰名不同, 未覆盖。

### 静态核心内嵌动态库的 PIC

- [ ] Infra / Mirfak / Caelum 等静态库内嵌进 Engine.dll / Game.dll 时, 非 Windows
      需要 `-fPIC`; 当前**未**给这些目标加 `pictor_enable_pic`(Windows 无此要求)。
      macOS/Linux 上不加会因非 PIC 对象进入 .so/.dylib 而链接失败。

### 引擎 C++ API 在非 Windows 的导出

- [ ] Windows 用 `WINDOWS_EXPORT_ALL_SYMBOLS` 导出 Engine 的 C++ API; 非 Windows
      依赖默认可见性, **未显式标记**(无 `PICTOR_ENGINE_API`)。需验证 Game 在
      Linux/macOS 上能否解析 Engine 的 C++ 符号(`RendererSubsystem::frameMouse`、
      `UiSubsystem::root`、ISubModule 相关等), 或决定收紧为
      `-fvisibility=hidden` + 显式导出宏。

### 动态模块加载与运行时部署

- [ ] `ModuleLoader` 的 `dlopen(RTLD_LOCAL)` 加载 Engine、Game 再经 `DT_NEEDED`
      解析 Engine 符号的整条路径, 未在 macOS/Linux 实测(重复加载同一 Engine、
      dlopen 顺序、符号解析优先级)。
- [ ] macOS 的 `@rpath` / `install_name`(`-DCMAKE_INSTALL_NAME_DIR=@rpath`)、
      Linux 的 `$ORIGIN` 运行时库部署**未实现/未验证**; 当前仅 Windows 靠"同目录"
      解析, 设计文档运行时部署节尚未落地。

### 路径 B(PICTOR_WITH_ENGINE=OFF)

- [ ] 路径 B(game.dll 内嵌核心 + shell/RootEntry 自驱动)仅在 Windows 编译通过并
      运行冒烟; macOS/Linux 未构建、未运行。
