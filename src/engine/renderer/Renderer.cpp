// Renderer.cpp — 窗口生命周期 / 原生句柄 / 事件轮询实现.

#include "Renderer.h"

#include <SDL3/SDL.h>
#if defined(SDL_PLATFORM_MACOS)
#include <SDL3/SDL_metal.h>
#endif

#include <stdexcept>
#include <string>

namespace pictor::render {

Renderer::Renderer(std::string const& Title, int32_t Width, int32_t Height) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        throw std::runtime_error(std::string("SDL_Init 失败: ") + SDL_GetError());
    }

    uint32_t Flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
#if defined(SDL_PLATFORM_MACOS)
    // macOS: RHI 需要的原生句柄是 CAMetalLayer(VK_EXT_metal_surface), 必须经
    // SDL_Metal_CreateView 为窗口附加 SDL 管理的 Metal 视图; 视图须在窗口显示
    // 前创建, 故先以 HIDDEN 创建, 建视图后再显示(与 SDL3Backend 同策略).
    Flags |= SDL_WINDOW_HIDDEN;
#endif

    Window = SDL_CreateWindow(Title.c_str(), Width, Height, Flags);
    if (!Window) {
        SDL_Quit();
        throw std::runtime_error(std::string("SDL_CreateWindow 失败: ") + SDL_GetError());
    }

#if defined(SDL_PLATFORM_MACOS)
    MetalView = SDL_Metal_CreateView(Window);
    if (!MetalView) {
        SDL_DestroyWindow(Window);
        Window = nullptr;
        SDL_Quit();
        throw std::runtime_error(std::string("SDL_Metal_CreateView 失败: ") + SDL_GetError());
    }
    SDL_ShowWindow(Window);
#endif

    int PixelW = 0, PixelH = 0;
    SDL_GetWindowSizeInPixels(Window, &PixelW, &PixelH);
    PixelWidth = PixelW > 0 ? static_cast<uint32_t>(PixelW) : static_cast<uint32_t>(Width);
    PixelHeight = PixelH > 0 ? static_cast<uint32_t>(PixelH) : static_cast<uint32_t>(Height);
}

Renderer::~Renderer() {
    if (Window) {
#if defined(SDL_PLATFORM_MACOS)
        // Metal 视图必须先于窗口销毁(SDL_Metal_DestroyView 契约)
        if (MetalView) {
            SDL_Metal_DestroyView(MetalView);
        }
#endif
        SDL_DestroyWindow(Window);
    }
    SDL_Quit();
}

bool Renderer::pollEvents() {
    bool IsQuit = false;
    SDL_Event Event;
    while (SDL_PollEvent(&Event)) {
        switch (Event.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                IsQuit = true;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                PixelWidth = static_cast<uint32_t>(Event.window.data1);
                PixelHeight = static_cast<uint32_t>(Event.window.data2);
                if (PixelWidth > 0 && PixelHeight > 0) {
                    // 尺寸变化缓冲为待处理事件, 由引擎主循环驱动交换链重建
                    PendingWidth = PixelWidth;
                    PendingHeight = PixelHeight;
                    HasPendingResize = true;
                }
                break;
            // ---- 指针输入(SDL3 坐标为窗口本地逻辑点; 窗口未设高 DPI,
            //      逻辑尺寸 == 物理像素, 与渲染层 DPI=1 约定自洽) ----
            case SDL_EVENT_MOUSE_MOTION:
                Mouse.X = Event.motion.x;
                Mouse.Y = Event.motion.y;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (Event.button.button == SDL_BUTTON_LEFT) {
                    Mouse.X = Event.button.x;
                    Mouse.Y = Event.button.y;
                    Mouse.Pressed = true;
                    Mouse.Held = true;
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (Event.button.button == SDL_BUTTON_LEFT) {
                    Mouse.Released = true;
                    Mouse.Held = false;
                }
                break;
            default:
                break;
        }
    }
    return !IsQuit;
}

MouseState Renderer::takeMouseState() noexcept {
    MouseState const Snapshot = Mouse;
    Mouse.Pressed = false;   // 按压/释放边沿只存活一帧(消费即清)
    Mouse.Released = false;
    return Snapshot;
}

void* Renderer::nativeWindowHandle() const noexcept {
    if (!Window) {
        return nullptr;
    }
#if defined(SDL_PLATFORM_WINDOWS)
    SDL_PropertiesID const Properties = SDL_GetWindowProperties(Window);
    return SDL_GetPointerProperty(Properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(SDL_PLATFORM_MACOS)
    // RHI 需要 CAMetalLayer(VK_EXT_metal_surface), 而非 NSWindow:
    // 交出 SDL 管理的 Metal 视图的 backing layer, 生命周期随窗口.
    return MetalView ? SDL_Metal_GetLayer(MetalView) : nullptr;
#else
    return nullptr;   // 其余平台 RHI 尚无 surface 支持, 交由其报出明确错误
#endif
}

bool Renderer::takePendingResize(uint32_t& OutWidth, uint32_t& OutHeight) noexcept {
    if (!HasPendingResize) {
        return false;
    }
    OutWidth = PendingWidth;
    OutHeight = PendingHeight;
    HasPendingResize = false;
    return true;
}

} // namespace pictor::render
