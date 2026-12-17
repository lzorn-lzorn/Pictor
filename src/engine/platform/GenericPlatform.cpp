// GenericPlatform.cpp — SDL3-backed platform implementation.

#include <engine/platform/GenericPlatform.hpp>
#include <engine/platform/GenericWindow.hpp>

#include <SDL3/SDL.h>

#include <stdexcept>
#include <string>

namespace pictor::platform {

GenericPlatform::~GenericPlatform() {
    shutdown();
}

bool GenericPlatform::init() {
    if (Initialized) {
        return true;
    }
    // SDL_Init 自带引用计数: 与引擎内其他 SDL 使用者(Renderer 等)可安全共存.
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return false;
    }
    Initialized = true;
    return true;
}

void GenericPlatform::shutdown() noexcept {
    if (Initialized) {
        SDL_Quit();
        Initialized = false;
    }
}

std::unique_ptr<IGenericWindow> GenericPlatform::createWindow(const WindowDescriptor &Desc) {
    if (!Initialized && !init()) {
        throw std::runtime_error(std::string("GenericPlatform::init 失败: ") + SDL_GetError());
    }
    return std::make_unique<GenericWindow>(Desc);
}

} // namespace pictor::platform
