//
// RootEntry.cpp — 无引擎路径的根入口(宿主直接加载 game.dll)
//
// 流程(路径 B, PICTOR_WITH_ENGINE=OFF, 未劫持 main 的默认路径):
//   ① infra 初始化(InfraDriver.boot, 固定顺序):
//       内存分配器 → 日志系统 → watchdog → 任务线程池 → 底层 UI(平台窗口/
//       事件)→ RHI 渲染器;
//   ② 未启用引擎: infra 初始化结束之后直接拉起 game ——
//       mirfak 渲染服务 → Game 主循环(立即模式 UI, 无 caelum 保留模式树);
//   ③ 逆序关闭.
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

    // —— ① infra 初始化: 内存分配器/日志/watchdog/线程池/底层UI/RHI ——
    infra::InfraDriver Driver;
    if (auto Boot = Driver.boot({}); !Boot) {
        std::fprintf(stderr, "[pictor] infra 初始化失败: %s\n", Boot.error().Message.c_str());
        return 1;
    }

    // —— ② 未启用引擎: infra 初始化结束之后直接拉起 game ——
    // 渲染服务(设备侧缓存 + RDG 帧编排; 交换链由底座就绪)
    pictor::mirfak::RenderSettings Settings;
    Settings.MaxFramesInFlight = pictor::rhi::RhiSystem::self().framesInFlight();
    if (!pictor::mirfak::RenderService::self().initialize(Settings)) {
        std::fprintf(stderr, "[pictor] mirfak 渲染服务初始化失败\n");
        Driver.shutdown();
        return 1;
    }
    // W4: initialize(主线程)完成后启动独立渲染线程; 录制不再发生在主循环。
    if (!pictor::mirfak::RenderService::self().startRenderThread()) {
        std::fprintf(stderr, "[pictor] mirfak 渲染线程启动失败\n");
        pictor::mirfak::RenderService::self().shutdown();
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
            // W4: resize 投递渲染线程(帧首消费并重建交换链), 主线程不再直调。
            pictor::mirfak::RenderService::self().enqueueResize(Input.ResizeWidth, Input.ResizeHeight);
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
            .RightPressed = Input.RightPressed,
            .RightHeld    = Input.RightHeld,
            .RelX         = Input.MouseRelX,
            .RelY         = Input.MouseRelY,
            .HeldKeys     = Input.HeldKeys,
        });
    }

    GameInstance.shutdown();
    // W4: 停渲染线程(哨兵 → join, 之后无新录制)再排空在途帧(槽位 fence),
    // 然后释放渲染服务缓存; RHI 归底座逆序关闭。
    pictor::mirfak::RenderService::self().stopRenderThread();
    if (pictor::rhi::RhiSystem::self().isInitialized()) {
        pictor::rhi::RhiSystem::self().waitForAllFrames();
    }
    pictor::mirfak::RenderService::self().shutdown();
    Driver.shutdown();
    return 0;
}
