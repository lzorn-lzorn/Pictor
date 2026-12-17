// IGenericPlatform.h — platform abstraction interface (I-prefixed).
//
// GenericPlatform 层把"窗口 / 事件 / 原生句柄"从具体平台(SDL3 / Win32 / X11
// / Cocoa)中抽象出来:
//   * IGenericPlatform: 平台初始化与窗口工厂;
//   * IGenericWindow:   单一窗口的生命周期、事件轮询、尺寸查询与原生句柄
//                       (HWND / ANativeWindow / NSView ...), RHI 通过该句柄
//                       创建 surface.
//
// 契约: 窗口原生句柄的生命周期由窗口对象保证; RHI 初始化期间句柄必须有效.

#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace pictor::platform {

// 窗口创建参数
struct WindowDescriptor {
    std::string Title{"Pictor"};
    int         Width{1280};
    int         Height{720};
    bool        Resizable{true};
};

// 平台无关的窗口抽象
class IGenericWindow {
public:
    virtual ~IGenericWindow() = default;

    IGenericWindow(const IGenericWindow &) = delete;
    IGenericWindow &operator=(const IGenericWindow &) = delete;

    // 平台原生句柄: Windows=HWND; Android=ANativeWindow*; 其余平台见实现注释
    [[nodiscard]] virtual void *getNativeHandle() const noexcept = 0;

    // 轮询窗口事件; 返回 false 表示用户请求退出
    [[nodiscard]] virtual bool pollEvents() = 0;

    // 像素尺寸(高 DPI 下与逻辑尺寸不同); 交换链应以像素尺寸创建
    [[nodiscard]] virtual uint32_t getPixelWidth() const noexcept = 0;
    [[nodiscard]] virtual uint32_t getPixelHeight() const noexcept = 0;

    // 自上次 clearResizedFlag 以来是否发生过尺寸变化
    [[nodiscard]] virtual bool wasResized() const noexcept = 0;
    virtual void            clearResizedFlag() noexcept = 0;

protected:
    IGenericWindow() = default;
};

// 平台抽象接口: 初始化 / 窗口工厂 / 关闭
class IGenericPlatform {
public:
    virtual ~IGenericPlatform() = default;

    IGenericPlatform(const IGenericPlatform &) = delete;
    IGenericPlatform &operator=(const IGenericPlatform &) = delete;

    // 初始化平台子系统(视频/事件); 幂等, 失败返回 false
    [[nodiscard]] virtual bool init() = 0;

    // 关闭平台子系统(幂等); 所有窗口必须先于 shutdown 销毁
    virtual void shutdown() noexcept = 0;

    // 创建窗口; 失败抛出 std::runtime_error
    [[nodiscard]] virtual std::unique_ptr<IGenericWindow> createWindow(const WindowDescriptor &Desc) = 0;

protected:
    IGenericPlatform() = default;
};

} // namespace pictor::platform
