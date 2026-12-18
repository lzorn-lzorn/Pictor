//
// Engine.cpp — 引擎外壳实现(委托给 Initializer)
//

#include <engine/Engine.hpp>
#include <engine/initializer/Initializer.hpp>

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
    return InitializerPtr->Initialize();
}

bool Engine::tick() {
    return InitializerPtr ? InitializerPtr->Tick() : false;
}

int Engine::loop() {
    while (tick()) {
    }
    return 0;
}

void Engine::shutdown() noexcept {
    if (InitializerPtr) {
        InitializerPtr->Shutdown();
        InitializerPtr.reset();
    }
}

infra::WorkerPool& Engine::taskPool() noexcept {
    return InitializerPtr->taskPool();
}

} // namespace pictor
