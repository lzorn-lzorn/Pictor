//
// Engine.cpp — 引擎外壳实现(组合 Initializer 与 ModuleManager)
//

#include <engine/Engine.hpp>

#include <engine/initializer/Initializer.hpp>
#include <engine/module/GameModule.hpp>
#include <engine/module/ModuleManager.hpp>
#include <engine/module/RenderModule.hpp>
#include <engine/module/UiModule.hpp>

#include <exception>
#include <string>

namespace pictor {

Engine& Engine::self() noexcept {
    static Engine GEngine;
    return GEngine;
}

Engine::~Engine() = default;

std::expected<void, infra::TaskError> Engine::initialize(EngineConfig const& Config) {
    InitializerPtr = std::make_unique<Initializer>();
    if (!InitializerPtr->PreInitialize(Config)) {
        InitializerPtr.reset();
        return std::unexpected(infra::makeScopeFailedError("引擎引导(PreInitialize)失败"));
    }

    // 模块管理器 + 内置模块: 注册顺序 = tick 顺序 = 关闭逆序
    //   renderer(事件/交换链/帧输入)→ ui(caelum 框架)→ game(场景与帧逻辑)
    ModuleManagerPtr = std::make_unique<ModuleManager>(*InitializerPtr);
    ModuleManagerPtr->registerModule(std::make_unique<RenderModule>(Config));
    ModuleManagerPtr->registerModule(std::make_unique<UiModule>());
    ModuleManagerPtr->registerModule(std::make_unique<GameModule>());

    if (auto Result = ModuleManagerPtr->initialize(); !Result) {
        shutdown();   // 回滚(幂等): 模块 ⑦⑧ → 子系统逆拓扑 → 池/日志收尾
        return Result;
    }
    return {};
}

std::expected<void, infra::TaskError> Engine::tick() {
    if (!ModuleManagerPtr) {
        return std::unexpected(infra::makeScopeFailedError("引擎未初始化"));
    }
    return ModuleManagerPtr->tick();
}

std::expected<int, infra::TaskError> Engine::loop() noexcept {
    try {
        for (;;) {
            auto const Result = tick();
            if (Result) {
                continue;
            }
            // 值通道携带停止原因: 退出请求是正常停止(退出码 0), 其余为故障
            if (Result.error().Code == infra::makeTaskErrorCode(infra::ETaskErrorCode::QuitRequested)) {
                return 0;
            }
            return std::unexpected(Result.error());
        }
    } catch (std::exception const& Error) {
        // 冷路径异常: 不应发生的故障, 转为值通道错误带出
        return std::unexpected(infra::makeScopeFailedError(
            std::string("主循环异常: ") + Error.what()));
    } catch (...) {
        return std::unexpected(infra::makeScopeFailedError("主循环未知异常"));
    }
}

void Engine::shutdown() noexcept {
    if (ModuleManagerPtr) {
        ModuleManagerPtr->shutdown();   // 模块 ⑦⑧ + 子系统逆拓扑(幂等)
        ModuleManagerPtr.reset();       // 模块实例在此析构
    }
    if (InitializerPtr) {
        InitializerPtr->shutdown();     // 子系统对象析构 + 池停止 + LOG 落盘
        InitializerPtr.reset();
    }
}

infra::WorkerPool& Engine::getTaskPool() noexcept {
    return InitializerPtr->getTaskPool();
}

} // namespace pictor
