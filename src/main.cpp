// Pictor — 引擎入口: 解析配置并驱动 Engine 的 启动 / 帧循环 / 关闭.
#include <runtime/engine/Engine.hpp>

#include <cstdio>

int main(int /*argc*/, char** /*argv*/) {
    // TODO: 解析命令行 / 加载 ini 配置(infra::serde) → EngineConfig
    pictor::runtime::EngineConfig Config;
    Config.Title = "Pictor";

    auto Result = pictor::runtime::Engine::self().initialize(Config);
    if (!Result) {
        std::fprintf(stderr, "[pictor] 引擎初始化失败: %s\n", Result.error().Message.c_str());
        return 1;
    }

    while (pictor::runtime::Engine::self().tick()) {
        // 主循环由 Engine::tick 驱动(事件 + 渲染)
    }

    pictor::runtime::Engine::self().shutdown();
    return 0;
}
