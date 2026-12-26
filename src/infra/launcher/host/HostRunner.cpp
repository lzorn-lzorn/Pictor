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
#include <infra/platform/system/SystemInfo.hpp>

#include <cstdio>
#include <filesystem>
#include <string_view>

#if defined(_WIN32)
#    include <windows.h>
#endif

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
namespace {

// 裸模块名解析为显式路径, 兼容两种运行布局:
//   * 构建树(开发): 模块与宿主同处 bin/ —— 取 <exe>/<name>;
//   * 安装树(发行): 模块在 <exe>/../lib/ —— 取 <exe>/../lib/<name>.
// 显式路径(绝对或含目录分量)原样返回; 两者都不存在时退回裸名,
// 交平台 loader 按旧行为兜底.
[[nodiscard]] std::filesystem::path resolveRootModule(std::filesystem::path const& Requested) {
    if (Requested.is_absolute() || Requested.has_parent_path()) {
        return Requested;
    }
    std::error_code Ec;
    std::filesystem::path const ExeDir = infra::getExecutableDirectory();

    std::filesystem::path Candidate = ExeDir / Requested;
    if (std::filesystem::exists(Candidate, Ec) && !Ec) {
        return Candidate;
    }
    Candidate = ExeDir / ".." / "lib" / Requested;
    if (std::filesystem::exists(Candidate, Ec) && !Ec) {
        return Candidate;
    }
    return Requested;
}

} // namespace

int RunPictorHost(int Argc, char** Argv) {
    std::filesystem::path RootModule = DefaultRootModule;
    constexpr std::string_view ModuleOption = "--module=";
    for (int Index = 1; Index < Argc; ++Index) {
        std::string_view const Argument = Argv[Index];
        if (Argument.starts_with(ModuleOption)) {
            RootModule = Argument.substr(ModuleOption.size());
        }
    }

#if defined(_WIN32)
    // 安装树布局: 引擎/游戏模块与第三方共享运行库(SDL3 等)同处 <exe>/../lib.
    // 显式路径加载模块后, 模块导入的 DLL 仍按 Windows 搜索序(不含 lib/)解析,
    // 因此先把 lib/ 加入进程 DLL 搜索路径; 构建树无该目录, 自动跳过.
    {
        std::filesystem::path const LibDir =
            std::filesystem::path(infra::getExecutableDirectory()) / ".." / "lib";
        if (std::filesystem::exists(LibDir)) {
            ::SetDllDirectoryW(LibDir.wstring().c_str());
        }
    }
#endif

    auto Loaded = ModuleHandle::load(resolveRootModule(RootModule));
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
