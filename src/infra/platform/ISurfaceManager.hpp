// ISurfaceManager.hpp — 呈现面子模块接口: RHI 交接面.
//
// 职责边界: GenericApplication 不认知 D3D / Vulkan / Metal —— 它只保证
// "原生窗口句柄 + 呈现时机"; 交换链如何创建是 RHI(ISurfaceProvider)
// 按 NativeWindowHandle.Backend 标签自己解释的事. 窗口模块与渲染解耦是
// 现代引擎的一致做法(Godot4 DisplayServer/RenderingDevice、SDL3 video/gpu、
// raw-window-handle 同思路).

#pragma once

#include <infra/platform/IWindowManager.hpp>
#include <infra/platform/PlatformTypes.hpp>

namespace infra {

// ============================ 描述与状态 ===================================

/**
 * @brief 呈现模式(vsync 策略).
 */
enum class EPresentMode : uint8_t {
    Immediate,   ///< 不等待垂直同步(可能撕裂)
    Fifo,        ///< 标准垂直同步(帧队列)
    FifoRelaxed, ///< 垂直同步但迟到帧允许立即呈现(低延迟折中)
};

/**
 * @brief 呈现面创建参数.
 */
struct SurfaceDescriptor {
    WindowRef   Window{InvalidWindow};
    EPresentMode Present{EPresentMode::Fifo};
    uint32_t    Width{0};    ///< 物理像素; 0 = 跟随窗口当前像素尺寸
    uint32_t    Height{0};   ///< 物理像素; 0 = 跟随窗口当前像素尺寸
    bool        Hdr{false};
};

/**
 * @brief 呈现面运行时信息.
 */
struct SurfaceInfo {
    WindowRef   Window{InvalidWindow};
    EPresentMode Present{EPresentMode::Fifo};
    uint32_t    Width{0};    ///< 物理像素
    uint32_t    Height{0};
};

// ============================ RHI 侧接口 ===================================

/**
 * @brief 呈现面提供者(RHI 实现并注册到 ISurfaceManager).
 * @note 交换链对象的类型由 RHI 自定(void* 回传), 平台层仅做生命周期转发.
 *       创建/销毁/调整须在主线程, 呈现可在渲染线程.
 */
class ISurfaceProvider {
public:
    virtual ~ISurfaceProvider() = default;

    /**
     * @brief 为窗口创建交换链.
     * @param Handle 原生窗口句柄(按 Backend 标签解释)
     * @param Desc 创建参数
     * @return RHI 侧交换链对象; 失败返回 nullptr.
     */
    [[nodiscard]] virtual void *createSwapchain(NativeWindowHandle const& Handle,
                                                SurfaceDescriptor const& Desc) = 0;

    /// @brief 销毁交换链.
    virtual void destroySwapchain(void *Swapchain) noexcept = 0;

    /**
     * @brief 呈现一帧.
     * @param Swapchain RHI 侧交换链对象
     * @return 呈现成功返回 true.
     */
    virtual bool presentSwapchain(void *Swapchain) noexcept = 0;

    /// @brief 交换链尺寸调整(窗口像素尺寸变化后, 主线程).
    virtual void resizeSwapchain(void *Swapchain, uint32_t Width, uint32_t Height) noexcept = 0;
};

// ============================ 接口 =========================================

/**
 * @brief 呈现面管理器: 交换链生命周期的平台侧登记与转发.
 * @note 线程契约: 创建/销毁/调整须在主线程; presentSurface 可在渲染线程.
 */
class ISurfaceManager {
public:
    virtual ~ISurfaceManager() = default;

    /**
     * @brief 注册呈现面提供者(引擎初始化期间由 RHI 调用一次).
     * @param Provider RHI 侧实现; nullptr 注销
     */
    virtual void setSurfaceProvider(ISurfaceProvider *Provider) noexcept = 0;

    /**
     * @brief 创建呈现面.
     * @param Desc 创建参数; Width/Height 为 0 时取窗口当前像素尺寸
     * @return 呈现面句柄; 失败返回 InvalidSurface 并设置 lastError.
     */
    [[nodiscard]] virtual SurfaceRef createSurface(SurfaceDescriptor const& Desc) noexcept = 0;

    /// @brief 销毁呈现面; 句柄立即失效.
    virtual bool destroySurface(SurfaceRef Surface) noexcept = 0;

    /// @brief 调整呈现面尺寸(物理像素); 窗口像素变化时由引擎调用.
    virtual bool resizeSurface(SurfaceRef Surface, uint32_t Width, uint32_t Height) noexcept = 0;

    /// @brief 呈现一帧(渲染线程可调).
    virtual bool presentSurface(SurfaceRef Surface) noexcept = 0;

    /**
     * @brief 更新呈现模式; 生效于下一次交换链重建.
     * @return 记录成功返回 true.
     */
    virtual bool setPresentMode(SurfaceRef Surface, EPresentMode Present) noexcept = 0;

    /// @brief 呈现面运行时信息; 句柄无效返回默认值并设置 getLastError.
    [[nodiscard]] virtual SurfaceInfo getSurfaceInfo(SurfaceRef Surface) const noexcept = 0;

    /// @brief 最近一次失败的结构化错误.
    [[nodiscard]] virtual PlatformError const& lastError() const noexcept = 0;
};

} // namespace infra
