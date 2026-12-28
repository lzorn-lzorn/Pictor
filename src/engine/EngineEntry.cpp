//
// EngineEntry.cpp — 引擎根入口(宿主经 PictorRootEntry 加载 engine.dll)
//
// 流程(PICTOR_WITH_ENGINE=ON, 未劫持 main 的默认路径):
//
//   ① infra 初始化(InfraDriver.boot, 固定顺序):
//       内存分配器 → 日志系统 → watchdog → 任务线程池 → 底层 UI(平台窗口/
//       事件)→ RHI 渲染器;
//   ② 拉起引擎: Engine::initialize —— 调用引擎初始化器(Initializer):
//       接入底座 → 注册内置系统(renderer/ui)→ 执行引擎初始化器启动引擎
//       系统(子系统依赖图并行)→ 初始化完成末段拉起 Game 模块(game.dll
//       的 GameplaySubsystem, 硬依赖 renderer 就绪);
//   ③ 主循环 → Engine::shutdown → InfraDriver.shutdown(逆序).
//
// PICTOR_WITH_ENGINE=OFF 时本 TU 不编译; 宿主直接加载 game.dll
// (game/shell/RootEntry.cpp: infra 初始化结束之后直接拉起 game).
//

#include <infra/launcher/driver/InfraDriver.hpp>

#include <engine/Engine.hpp>

#include <cstdio>

// 根入口导出(宿主经 dlsym/GetProcAddress 按未修饰名解析, 必须显式导出;
// Windows 上亦由 WINDOWS_EXPORT_ALL_SYMBOLS 覆盖, 此处显式声明求齐)
#if defined(_WIN32)
#  define PICTOR_ROOT_ENTRY_API __declspec(dllexport)
#else
#  define PICTOR_ROOT_ENTRY_API __attribute__((visibility("default")))
#endif

extern "C" PICTOR_ROOT_ENTRY_API int PictorRootEntry(int argc, char** argv) {
    (void)argc;
    (void)argv;

    // —— 1. infra 初始化: 内存分配器/日志/watchdog/线程池/底层UI/RHI ——
    infra::InfraDriver Driver;
    if (auto Boot = Driver.boot({}); !Boot) {
        std::fprintf(stderr, "[pictor] infra 初始化失败: %s\n", Boot.error().Message.c_str());
        return 1;
    }

    // —— 2. 拉起引擎: 引擎初始化器(启动引擎系统, 末段拉起 Game 模块) ——
    pictor::EngineConfig Config;   // 默认: GameModule = "game.dll"
    if (auto Init = pictor::Engine::self().initialize(Config, Driver); !Init) {
        std::fprintf(stderr, "[pictor] 引擎初始化失败: %s\n", Init.error().Message.c_str());
        Driver.shutdown();
        return 1;
    }

    // —— 3. 主循环 → 引擎关闭 → infra 逆序关闭 ——
    auto Loop = pictor::Engine::self().loop();
    pictor::Engine::self().shutdown();
    Driver.shutdown();

    if (!Loop) {
        std::fprintf(stderr, "[pictor] 主循环停止: %s\n", Loop.error().Message.c_str());
        return 1;
    }
    return *Loop;
}
