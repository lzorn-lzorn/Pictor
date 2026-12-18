//
// Engine.cpp — 引擎外壳实现(委托给 Initializer)
//

#include <engine/Engine.hpp>
#include <engine/initializer/Initializer.hpp>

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
        return std::unexpected(infra::makeScopeFailedError("引擎引导(PreInitialize)失败"));
    }
    return InitializerPtr->initialize();
}

std::expected<void, infra::TaskError> Engine::tick() {
    if (!InitializerPtr) {
        return std::unexpected(infra::makeScopeFailedError("引擎未初始化"));
    }
    return InitializerPtr->tick();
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
    if (InitializerPtr) {
        InitializerPtr->shutdown();
        InitializerPtr.reset();
    }
}

infra::WorkerPool& Engine::getTaskPool() noexcept {
    return InitializerPtr->getTaskPool();
}

} // namespace pictor
