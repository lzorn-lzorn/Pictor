// GenericWindow.hpp — SDL3-backed window implementing IGenericWindow.

#pragma once

#include <engine/platform/IGenericPlatform.h>

struct SDL_Window;

namespace pictor::platform {

class GenericWindow final : public IGenericWindow {
public:
    explicit GenericWindow(const WindowDescriptor &Desc);
    ~GenericWindow() override;

    GenericWindow(const GenericWindow &) = delete;
    GenericWindow &operator=(const GenericWindow &) = delete;

    [[nodiscard]] void *getNativeHandle() const noexcept override;
    [[nodiscard]] bool  pollEvents() override;
    [[nodiscard]] uint32_t getPixelWidth() const noexcept override;
    [[nodiscard]] uint32_t getPixelHeight() const noexcept override;
    [[nodiscard]] bool wasResized() const noexcept override;
    void               clearResizedFlag() noexcept override;

private:
    SDL_Window *Window = nullptr;
    void       *NativeHandle = nullptr;   // HWND (Windows); 缓存, 避免每次查属性
    bool        Resized = false;
};

} // namespace pictor::platform
