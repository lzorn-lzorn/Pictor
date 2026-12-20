//
// EngineEntry.cpp — 引擎根入口(宿主经 PictorRootEntry 加载 engine.dll)
//
// 流程(路径 A, PICTOR_WITH_ENGINE=ON):
//   InfraDriver.boot(底层底座: 内存/日志/任务池/窗口/RHI)
//     → Engine::initialize(内置 renderer/ui 模块 + 动态加载 game.dll)
//     → Engine::loop → Engine::shutdown → InfraDriver.shutdown.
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

    infra::InfraDriver Driver;
    if (auto Boot = Driver.boot({}); !Boot) {
        std::fprintf(stderr, "[pictor] 底层底座启动失败: %s\n", Boot.error().Message.c_str());
        return 1;
    }

    pictor::EngineConfig Config;   // 默认: GameModule = "game.dll"
    if (auto Init = pictor::Engine::self().initialize(Config, Driver); !Init) {
        std::fprintf(stderr, "[pictor] 引擎初始化失败: %s\n", Init.error().Message.c_str());
        Driver.shutdown();
        return 1;
    }

    auto Loop = pictor::Engine::self().loop();
    pictor::Engine::self().shutdown();
    Driver.shutdown();

    if (!Loop) {
        std::fprintf(stderr, "[pictor] 主循环停止: %s\n", Loop.error().Message.c_str());
        return 1;
    }
    return *Loop;
}
