// Renderer.cpp — implementation of the renderer: SDL window ownership and the
// event loop.
//
// TODO(Rhi 重构中): 渲染后端(Rhi)按 pictor::rhi 方向重建中, 本文件当前只保留
// 窗口生命周期与事件轮询; 渲染相关调用为占位, 待新 Rhi 落地后接回.

#include "Renderer.h"

#include <SDL3/SDL.h>

#include <stdexcept>
#include <string>

namespace pictor::render
{

Renderer::Renderer(const std::string& Title, int Width, int Height)
{
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        throw std::runtime_error(std::string("SDL_Init failed: ") + SDL_GetError());
    }

    Window = SDL_CreateWindow(Title.c_str(), Width, Height,
                              SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!Window) {
        SDL_Quit();
        throw std::runtime_error(std::string("SDL_CreateWindow failed: ") + SDL_GetError());
    }

    // TODO(Rhi 重构中): 新 Rhi 落地后在此创建 Vulkan 后端(Rhi.emplace(Window)).
}

Renderer::~Renderer()
{
    // TODO(Rhi 重构中): Vulkan 后端必须先于窗口销毁(它持有 surface), 届时
    // 在 SDL_DestroyWindow 之前重置.
    if (Window) {
        SDL_DestroyWindow(Window);
    }
    SDL_Quit();
}

bool Renderer::pollEvents()
{
    bool IsQuit = false;
    SDL_Event Event;
    while (SDL_PollEvent(&Event)) {
        if (Event.type == SDL_EVENT_QUIT) {
            IsQuit = true;
        } else if (Event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            // TODO(Rhi 重构中): 通知交换链重建(Rhi->setFramebufferResized(true)).
        }
    }
    return !IsQuit;
}

}  // namespace pictor::render
