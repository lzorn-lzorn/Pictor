// GenericWindow.cpp — SDL3-backed window implementation.

#include <engine/platform/GenericWindow.hpp>

#include <SDL3/SDL.h>

#include <stdexcept>
#include <string>

namespace pictor::platform {

GenericWindow::GenericWindow(const WindowDescriptor &Desc) {
    Uint32 Flags = SDL_WINDOW_VULKAN;
    if (Desc.Resizable) {
        Flags |= SDL_WINDOW_RESIZABLE;
    }

    Window = SDL_CreateWindow(Desc.Title.c_str(), Desc.Width, Desc.Height, Flags);
    if (!Window) {
        throw std::runtime_error(std::string("SDL_CreateWindow 失败: ") + SDL_GetError());
    }

    // 提取平台原生句柄供 RHI 创建 surface 使用.
    //   Windows: HWND 指针(与 VK_KHR_win32_surface 对应)
    //   其余平台(如 X11)需要 Display* 等附加上下文, RHI 端暂不支持,
    //   此处返回空句柄并在 RHI 初始化时报出明确错误.
#if defined(SDL_PLATFORM_WINDOWS)
    NativeHandle = SDL_GetPointerProperty(SDL_GetWindowProperties(Window),
                                          SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
    NativeHandle = nullptr;
#endif
}

GenericWindow::~GenericWindow() {
    if (Window) {
        SDL_DestroyWindow(Window);
        Window = nullptr;
    }
}

void *GenericWindow::getNativeHandle() const noexcept {
    return NativeHandle;
}

bool GenericWindow::pollEvents() {
    bool QuitRequested = false;
    SDL_Event Event;
    while (SDL_PollEvent(&Event)) {
        switch (Event.type) {
            case SDL_EVENT_QUIT:
                QuitRequested = true;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                Resized = true;
                break;
            default:
                break;
        }
    }
    return !QuitRequested;
}

uint32_t GenericWindow::getPixelWidth() const noexcept {
    int W = 0;
    SDL_GetWindowSizeInPixels(Window, &W, nullptr);
    return static_cast<uint32_t>(W > 0 ? W : 0);
}

uint32_t GenericWindow::getPixelHeight() const noexcept {
    int H = 0;
    SDL_GetWindowSizeInPixels(Window, nullptr, &H);
    return static_cast<uint32_t>(H > 0 ? H : 0);
}

bool GenericWindow::wasResized() const noexcept {
    return Resized;
}

void GenericWindow::clearResizedFlag() noexcept {
    Resized = false;
}

} // namespace pictor::platform
