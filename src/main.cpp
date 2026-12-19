// ============================================================================
// main.cpp — 入口: 引擎完整流程
// ============================================================================
//
// 职责分工(场景数据由 Game 提供, 渲染器负责渲染):
//   main
//     └─ Engine::initialize
//          ├─ PreInitialize: 底层系统(内存分配器 / LOG / 任务线程池)
//          └─ initialize(子系统依赖图, 并行执行):
//               renderer 子系统 —— SDL 窗口 + RhiSystem(设备/交换链/RhiThread)
//                                  + mirfak::RenderService(RDG/材质/场景/UI)
//                 → gameplay 子系统 —— Game: 场景数据(网格/灯光/相机/调试线)
//                                       与每帧逻辑更新 / UI 构建 / 提交渲染
//     └─ Engine::loop → Engine::tick
//          ├─ 事件轮询(退出 / 窗口尺寸 / 指针输入)
//          ├─ 尺寸变化 → 交换链重建
//          └─ Game::tick(dt, 输入): 更新场景 → 构建 UI → RenderService 渲染
//     └─ Engine::shutdown(逆拓扑: gameplay → renderer → LOG 停止)
//
// 错误模型: 初始化与主循环均走值通道(std::expected<T, TaskError>);
// loop() noexcept —— 冷路径异常在内部 try-catch 后转为错误带出.

#include <engine/Engine.hpp>

#include <cstdio>

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    pictor::EngineConfig const Config;   // 默认: 1280×720, 标题 "Pictor"
    auto const Init = pictor::Engine::self().initialize(Config);
    if (!Init) {
        std::fprintf(stderr, "[pictor] 引擎初始化失败: %s\n", Init.error().Message.c_str());
        return 1;
    }

    auto const Loop = pictor::Engine::self().loop();
    pictor::Engine::self().shutdown();
    if (!Loop) {
        std::fprintf(stderr, "[pictor] 主循环停止: %s\n", Loop.error().Message.c_str());
        return 1;
    }
    return *Loop;
}
