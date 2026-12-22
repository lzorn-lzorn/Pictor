//
// HostRunner.cpp — 宿主启动流程实现(无 main; 供任意入口复用)
//
// 流程: 解析 --module=<路径>(缺省按编译选项取 engine.dll / game.dll)
//       → 加载根模块 → 调用其 C 链接入口 PictorRootEntry → 句柄析构自动卸载.
//
// 根模块契约(engine.dll / game.dll 各自导出, 按编译选项二选一加载):
//   extern "C" int PictorRootEntry(int argc, char** argv);
//
// "宿主极薄"约束的落点: 本 TU 不链接任何基础模块 —— 日志/内存/窗口/RHI
// 全部由根模块内部的 InfraDriver 启动, 宿主只做加载与转发.
//

#include <infra/launcher/host/HostRunner.hpp>

#include <infra/launcher/host/ModuleLoader.hpp>

#include <cstdio>
#include <filesystem>
#include <string_view>

// 根模块统一入口(仅声明; 实现位于 engine.dll 或 game.dll).
extern "C" int PictorRootEntry(int argc, char** argv);

// 默认根模块由编译选项决定(InfraLauncher 注入 PICTOR_WITH_ENGINE=1/0):
//   1 → 引擎模块(engine.dll / libEngine.dylib / libEngine.so);
//   0 → 游戏模块(game.dll / libGame.so, 游戏自驱动).
// 文件名经 CMake 以目标实际产物注入(PICTOR_*_MODULE_NAME), 不硬编码平台后缀.
#if defined(PICTOR_WITH_ENGINE) && PICTOR_WITH_ENGINE
inline constexpr char const* DefaultRootModule = PICTOR_ENGINE_MODULE_NAME;
#else
inline constexpr char const* DefaultRootModule = PICTOR_GAME_MODULE_NAME;
#endif

namespace infra {

int RunPictorHost(int Argc, char** Argv) {
    std::filesystem::path RootModule = DefaultRootModule;
    constexpr std::string_view ModuleOption = "--module=";
    for (int Index = 1; Index < Argc; ++Index) {
        std::string_view const Argument = Argv[Index];
        if (Argument.starts_with(ModuleOption)) {
            RootModule = Argument.substr(ModuleOption.size());
        }
    }

    auto Loaded = ModuleHandle::load(RootModule);
    if (!Loaded) {
        std::fprintf(stderr, "[pictor] %s\n", Loaded.error().Message.c_str());
        return 1;
    }

    auto Entry = loadModuleSymbol<decltype(&PictorRootEntry)>(*Loaded, "PictorRootEntry");
    if (!Entry) {
        std::fprintf(stderr, "[pictor] %s\n", Entry.error().Message.c_str());
        return 1;
    }

    int const ExitCode = (*Entry)(Argc, Argv);
    return ExitCode;
}

} // namespace infra
