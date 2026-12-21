//
// RootEntry.cpp — 无引擎路径的根入口(宿主直接加载 game.dll)
//
// 流程(路径 B, PICTOR_WITH_ENGINE=OFF):
//   InfraDriver.boot(底层底座: 内存/日志/任务池/窗口/RHI)
//     → mirfak 渲染服务 → Game 主循环(立即模式 UI, 无 caelum 保留模式树)
//     → 逆序关闭.
//
// 本 TU 与 engine 完全解耦: 基础模块(Infra/Mirfak/Caelum)由 game.dll 内嵌,
// 是进程内静态核心的唯一所有者.
//

#include <infra/launcher/driver/InfraDriver.hpp>
#include <infra/platform/GenericApplication.hpp>
#include <infra/platform/IWindowManager.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <mirfak/core/RenderService.hpp>

#include <caelum/Root.hpp>   // Game 持有 unique_ptr<Widget>: 析构需完整类型

#include <game/Game.hpp>

#include <chrono>
#include <cstdio>

// 根入口导出(宿主经 dlsym/GetProcAddress 按未修饰名解析, 必须显式导出)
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

    // 渲染服务(设备侧缓存 + RDG 帧编排; 交换链由底座就绪)
    pictor::mirfak::RenderSettings Settings;
    Settings.MaxFramesInFlight = pictor::rhi::RhiSystem::self().framesInFlight();
    if (!pictor::mirfak::RenderService::self().initialize(Settings)) {
        std::fprintf(stderr, "[pictor] mirfak 渲染服务初始化失败\n");
        Driver.shutdown();
        return 1;
    }

    pictor::Game GameInstance;
    if (!GameInstance.initialize()) {
        pictor::mirfak::RenderService::self().shutdown();
        Driver.shutdown();
        return 1;
    }

    auto LastTick = std::chrono::steady_clock::now();
    for (;;) {
        infra::FrameInputState const& Input = Driver.pollFrameInput();
        if (Input.QuitRequested) {
            break;
        }
        if (Input.HasResize) {
            pictor::rhi::RhiSystem::self().onResize(Input.ResizeWidth, Input.ResizeHeight);
        }
        auto const Now = std::chrono::steady_clock::now();
        float const DeltaSeconds = std::chrono::duration<float>(Now - LastTick).count();
        LastTick = Now;
        auto const WindowState = Driver.getApplication().getWindowManager().getState(
            Driver.getMainWindow());
        GameInstance.tick(DeltaSeconds, pictor::GameInput{
            .MouseX      = Input.MouseX,
            .MouseY      = Input.MouseY,
            .LeftPressed = Input.LeftPressed,
            .LeftHeld    = Input.LeftHeld,
            .ScreenWidth  = static_cast<float>(WindowState.Bounds.Width > 0 ? WindowState.Bounds.Width : 1280),
            .ScreenHeight = static_cast<float>(WindowState.Bounds.Height > 0 ? WindowState.Bounds.Height : 720),
        });
    }

    GameInstance.shutdown();
    if (pictor::rhi::RhiSystem::self().isInitialized()) {
        pictor::rhi::RhiSystem::self().waitForAllFrames();
    }
    pictor::mirfak::RenderService::self().shutdown();
    Driver.shutdown();
    return 0;
}
