// ============================================================================
// main.cpp — 入口: 引擎完整流程(子模块生命周期驱动)
// ============================================================================
//
// 职责分工(场景数据由 Game 提供, 渲染器负责渲染, UI 框架由 caelum 承接):
//   main
//     └─ Engine::initialize
//          ├─ PreInitialize: 底层系统(内存分配器 / LOG / 任务线程池)
//          └─ ModuleManager::initialize(ISubModule 生命周期节点 ②~⑤):
//               renderer 模块 —— RendererSubsystem: SDL 窗口 + RhiSystem
//                                  + mirfak::RenderService(RDG/材质/场景/UI)
//               ui 模块 —— UiSubsystem: caelum::ui::UiRoot(逻辑尺寸/输入/帧)
//               game 模块 —— GameplaySubsystem: Game 场景数据(网格/灯光/
//                              相机/调试线)与每帧逻辑 / UI 构建 / 提交渲染
//               → 子系统统一依赖图并行执行 → onPostInitialize 跨模块接线
//     └─ Engine::loop → Engine::tick → ModuleManager::tick(节点 ⑥):
//          ├─ renderer.tick: 事件轮询(退出 → QuitRequested)/ 交换链重建 /
//          │                 帧输入快照(ui/game 同帧只读)
//          ├─ ui.tick: 逻辑尺寸 + 输入翻译注入 UiRoot + 帧推进
//          └─ game.tick: Game::tick(dt, 输入): 更新场景 → 构建 UI → 渲染
//     └─ Engine::shutdown(ModuleManager::shutdown, 节点 ⑦⑧):
//          ├─ 模块级逆序 onPreShutdown → 子系统逆拓扑 onShutdown
//          │  (gameplay → renderer → LOG 停止)
//          └─ 模块级逆序 onShutdown → 池停止 / LOG 落盘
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
