// Renderer.h — 引擎渲染子系统: SDL3 窗口生命周期 + 原生表面句柄 + 事件轮询.
//
// 渲染后端(RHI)由 infra/rhi 的 RhiSystem 提供; 本类只负责:
//   * SDL3 窗口创建/销毁(macOS 附加 SDL 管理的 Metal 视图, 以暴露 CAMetalLayer);
//   * 事件轮询: 退出请求与窗口像素尺寸变化(尺寸变化供引擎驱动交换链重建);
//   * 向 RHI 暴露原生窗口句柄(Windows = HWND, macOS = CAMetalLayer; 其余平台
//     暂不支持, 返回 nullptr 由 RhiSystem 报出明确错误).
//
// 帧编排与三角形绘制不属于本类: 由 Game::tick 经 RhiSystem 驱动.

#pragma once

#include <SDL3/SDL_video.h>
#if defined(SDL_PLATFORM_MACOS)
#include <SDL3/SDL_metal.h>
#endif

#include <cstdint>
#include <string>

namespace pictor::render {

class Renderer {
public:
    Renderer(std::string const& Title, int32_t Width, int32_t Height);
    ~Renderer();

    Renderer(Renderer const&) = delete;
    Renderer& operator=(Renderer const&) = delete;

    /**
     * @brief 事件轮询
     * @return false 表示用户请求关闭窗口/退出
     */
    bool pollEvents();

    /**
     * @brief 原生窗口句柄(Windows = HWND, macOS = CAMetalLayer)
     * @return 句柄; 不支持的平台返回 nullptr
     */
    [[nodiscard]] void* nativeWindowHandle() const noexcept;

    /**
     * @brief 当前窗口像素尺寸(创建时初始化, 随像素尺寸事件更新)
     */
    [[nodiscard]] uint32_t pixelWidth() const noexcept { return PixelWidth; }
    [[nodiscard]] uint32_t pixelHeight() const noexcept { return PixelHeight; }

    /**
     * @brief 取走一次待处理的像素尺寸变化(引擎据此重建交换链)
     * @param OutWidth 输出新宽度
     * @param OutHeight 输出新高度
     * @return 有未处理的变化时为 true
     */
    [[nodiscard]] bool takePendingResize(uint32_t& OutWidth, uint32_t& OutHeight) noexcept;

private:
    SDL_Window* Window = nullptr;
#if defined(SDL_PLATFORM_MACOS)
    SDL_MetalView MetalView = nullptr;   // SDL 管理的 Metal 视图(必须先于窗口销毁)
#endif
    uint32_t PixelWidth = 0;
    uint32_t PixelHeight = 0;
    uint32_t PendingWidth = 0;
    uint32_t PendingHeight = 0;
    bool HasPendingResize = false;
};

} // namespace pictor::render
