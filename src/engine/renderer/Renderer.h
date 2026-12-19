// Renderer.h — 引擎渲染子系统: SDL3 窗口生命周期 + 原生表面句柄 + 事件轮询.
//
// 渲染后端(RHI)由 infra/rhi 的 RhiSystem 提供; mirfak 渲染服务
// (RenderService)由 Initializer 的 RendererSubsystem 初始化。本类只负责:
//   * SDL3 窗口创建/销毁(macOS 附加 SDL 管理的 Metal 视图, 以暴露 CAMetalLayer);
//   * 事件轮询: 退出请求 / 窗口像素尺寸变化 / 指针输入(鼠标位置与左键);
//   * 向 RHI 暴露原生窗口句柄(Windows = HWND, macOS = CAMetalLayer; 其余平台
//     暂不支持, 返回 nullptr 由 RhiSystem 报出明确错误).
//
// 职责边界: 窗口与输入属于引擎外壳; 场景数据由 Game 提供, 渲染由
// mirfak::RenderService 执行 —— 本类不触碰任何渲染管线状态.

#pragma once

#include <SDL3/SDL_video.h>
#if defined(SDL_PLATFORM_MACOS)
#include <SDL3/SDL_metal.h>
#endif

#include <cstdint>
#include <string>

namespace pictor::render {

/** @brief 一帧的指针(鼠标)输入快照; 坐标为窗口本地逻辑点。 */
struct MouseState {
    float X{0};
    float Y{0};
    bool  Pressed{false};   // 本帧左键按下(边沿; takeMouseState 后清除)
    bool  Released{false};  // 本帧左键释放(边沿; takeMouseState 后清除)
    bool  Held{false};      // 左键按住(拖拽)
};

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
     * @brief 取走本帧指针输入快照并清除按压边沿(每帧消费一次)。
     */
    [[nodiscard]] MouseState takeMouseState() noexcept;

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

    // 指针输入(事件轮询写入, takeMouseState 消费)
    MouseState Mouse;
};

} // namespace pictor::render
