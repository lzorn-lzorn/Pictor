// Renderer.h — high-level renderer: owns the SDL window and the Vulkan backend.
//
// TODO(Rhi 重构中): Vulkan 后端(Rhi)正按 pictor::rhi 方向重建, 旧 Rhi 类已
// 移除. 本类当前只保留 SDL 窗口生命周期与事件轮询; drawFrame / getFrameCount
// 为占位实现, 待新 Rhi 落地后接回真实渲染.

#pragma once

#include <SDL3/SDL_video.h>

#include <cstdint>
#include <string>

namespace pictor::render{
class Renderer {
public:
    Renderer(const std::string &Title, int Width, int Height);

    ~Renderer();

    Renderer(const Renderer &) = delete;

    Renderer &operator=(const Renderer &) = delete;

    // Returns false once the user has asked to close the window.
    bool pollEvents();

    // TODO(Rhi 重构中): 占位 —— 真实绘制待新 Rhi 后端落地后接回.
    void drawFrame() {
        ++FrameCount;
    }

    [[nodiscard]] std::uint64_t getFrameCount() const {
        return FrameCount;
    }

private:
    SDL_Window *Window = nullptr;
    std::uint64_t FrameCount = 0;   // TODO(Rhi 重构中): 之后由渲染后端统计
};
} // namespace pictor::render
