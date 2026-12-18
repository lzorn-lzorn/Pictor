// Pictor — 入口: 初始化引擎 → 事件循环 → 关闭, 其余职责全部交给 Engine.
//
// 启动流程(现代引擎结构):
//   main
//     └─ Engine::initialize
//          ├─ PreInitialize: 底层系统(内存分配器)→ LOG 系统 → 任务线程池
//          └─ Initialize(子系统依赖图, 并行执行):
//               renderer(窗口 + RHI 系统/RhiThread 提交线程)
//                 → gameplay(Game: 三角形资源创建)
//     └─ Engine::loop → Engine::tick
//          ├─ 事件轮询(退出 / 窗口尺寸)
//          ├─ 尺寸变化 → 交换链重建
//          └─ Game::tick(三角形录制 → RhiThread 提交/呈现)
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
