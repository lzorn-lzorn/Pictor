// MockBackend.hpp — 可脚本化的模拟后端(单元测试).
//
// MockBackend 模拟一个"桌面 + 移动特性混合"的环境: 一块 1920×1080 显示器、
// 可跟踪状态的窗口、可脚本化的安全区/软键盘遮挡/显示器热插拔/DPI 变化.
// 窗口状态变化会像真实系统一样发出事件(移动/缩放/焦点), 因此前端的事件
// 规范化、显示器对账、句柄失效等平台无关逻辑均可无 SDL 完整测试.

#pragma once

#include <infra/platform/IApplicationBackend.hpp>

#include <memory>

namespace infra::platform {

/**
 * @brief 可脚本化的模拟后端(仅测试使用, 不进引擎业务代码).
 */
class MockBackend final : public IApplicationBackend {
public:
    MockBackend() noexcept;
    ~MockBackend() override;

    [[nodiscard]] char const* getName() const noexcept override { return "mock"; }

    [[nodiscard]] bool init(BackendContext const& Ctx) override;
    void               shutdown() noexcept override;
    [[nodiscard]] AppCapabilities const& getCapabilities() const noexcept override;
    [[nodiscard]] char const* getBackendError() const noexcept override;

    void pumpNativeEvents(EPumpPolicy Policy, uint64_t TimeoutMicroseconds) noexcept override;

    [[nodiscard]] bool createNativeWindow(uint64_t Token, WindowDescriptor const& Desc) override;
    void               destroyNativeWindow(uint64_t Token) noexcept override;
    [[nodiscard]] bool setNativeWindowTitle(uint64_t Token, std::string_view Title) override;
    [[nodiscard]] bool setNativeWindowBounds(uint64_t Token, Rectangle Bounds) override;
    [[nodiscard]] bool setNativeWindowMinimumSize(uint64_t Token, uint32_t Width, uint32_t Height) override;
    [[nodiscard]] bool setNativeWindowMaximumSize(uint64_t Token, uint32_t Width, uint32_t Height) override;
    [[nodiscard]] bool setNativeWindowResizable(uint64_t Token, bool Resizable) override;
    [[nodiscard]] bool setNativeWindowMinimizable(uint64_t Token, bool Minimizable) override;
    [[nodiscard]] bool setNativeWindowMaximizable(uint64_t Token, bool Maximizable) override;
    [[nodiscard]] bool setNativeWindowClosable(uint64_t Token, bool Closable) override;
    [[nodiscard]] bool setNativeWindowDecorated(uint64_t Token, bool Decorated) override;
    [[nodiscard]] bool setNativeWindowTransparent(uint64_t Token, bool Transparent) override;
    [[nodiscard]] bool setNativeWindowFocusable(uint64_t Token, bool Focusable) override;
    [[nodiscard]] bool setNativeWindowModal(uint64_t Token, bool Modal) override;
    [[nodiscard]] bool setNativeWindowAlwaysOnTop(uint64_t Token, bool AlwaysOnTop) override;
    [[nodiscard]] bool setNativeWindowFullscreen(uint64_t Token, EFullscreenMode Mode, uint64_t MonitorToken) override;

    [[nodiscard]] bool setNativeWindowOpacity(uint64_t Token, float Opacity) override;
    [[nodiscard]] bool setNativeWindowAspectRatio(uint64_t Token, float MinAspect, float MaxAspect) override;
    [[nodiscard]] bool setNativeWindowIcon(uint64_t Token, uint32_t Width, uint32_t Height,
                                           std::span<uint8_t const> Rgba) override;
    [[nodiscard]] bool setNativeWindowShape(uint64_t Token, uint32_t Width, uint32_t Height,
                                            std::span<uint8_t const> Alpha) override;
    [[nodiscard]] bool setNativeWindowTaskbarProgress(uint64_t Token, float Progress) override;
    [[nodiscard]] bool setNativeWindowMouseGrab(uint64_t Token, bool MouseGrab) override;
    [[nodiscard]] bool setNativeWindowKeyboardGrab(uint64_t Token, bool KeyboardGrab) override;
    [[nodiscard]] bool setNativeWindowRelativeMouseMode(uint64_t Token, bool Enabled) override;
    [[nodiscard]] bool setNativeWindowMouseRect(uint64_t Token, Rectangle Rect) override;
    [[nodiscard]] bool setNativeWindowDarkTitlebar(uint64_t Token, bool DarkTitlebar) override;
    [[nodiscard]] bool setNativeWindowHitTest(uint64_t Token, WindowHitTestArea const& Area) override;
    [[nodiscard]] bool showNativeWindow(uint64_t Token) override;
    [[nodiscard]] bool hideNativeWindow(uint64_t Token) override;
    [[nodiscard]] bool minimizeNativeWindow(uint64_t Token) override;
    [[nodiscard]] bool maximizeNativeWindow(uint64_t Token) override;
    [[nodiscard]] bool restoreNativeWindow(uint64_t Token) override;
    [[nodiscard]] bool raiseNativeWindow(uint64_t Token) override;
    [[nodiscard]] WindowState queryNativeWindowState(uint64_t Token) const override;
    [[nodiscard]] SafeAreaInsets queryNativeSafeArea(uint64_t Token) const override;
    [[nodiscard]] KeyboardInsets queryNativeKeyboardInsets(uint64_t Token) const override;
    [[nodiscard]] NativeWindowHandle queryNativeWindowHandle(uint64_t Token) const override;

    [[nodiscard]] std::vector<uint64_t> getNativeMonitorTokens() const override;
    [[nodiscard]] uint64_t getNativePrimaryMonitor() const override;
    [[nodiscard]] uint64_t getNativeMonitorRevision() const noexcept override;
    [[nodiscard]] uint64_t getNativeMonitorOfWindow(uint64_t WindowToken) const override;
    [[nodiscard]] MonitorProperties queryNativeMonitorProperties(uint64_t MonitorToken) const override;
    [[nodiscard]] std::vector<DisplayMode> queryNativeDisplayModes(uint64_t MonitorToken) const override;
    [[nodiscard]] bool setNativeDisplayMode(uint64_t MonitorToken, DisplayMode const& Mode) override;

    [[nodiscard]] bool setNativeClipboardText(std::string_view Text) override;
    [[nodiscard]] std::string getNativeClipboardText() override;
    [[nodiscard]] bool hasNativeClipboardText() override;
    [[nodiscard]] bool startNativeTextInput(uint64_t WindowToken, Rectangle CaretRect) override;
    [[nodiscard]] bool stopNativeTextInput(uint64_t WindowToken) override;
    [[nodiscard]] bool isNativeTextInputActive(uint64_t WindowToken) const override;
    [[nodiscard]] bool setNativeCaretRect(uint64_t WindowToken, Rectangle CaretRect) override;
    [[nodiscard]] bool showNativeCursor(bool Show) override;
    [[nodiscard]] bool isNativeCursorVisible() override;
    [[nodiscard]] bool setNativeCursorShape(ECursorShape Shape) override;
    [[nodiscard]] bool warpNativePointer(uint64_t WindowToken, int32_t X, int32_t Y) override;

    [[nodiscard]] std::vector<FontDescriptor> enumerateNativeFonts() override;
    [[nodiscard]] FontMatchResult matchNativeFont(FontMatchRequest const& Request) override;
    [[nodiscard]] std::vector<FontMatchResult> getNativeFontFallbackChain(std::string_view Language) override;
    [[nodiscard]] uint64_t getNativeFontRevision() const noexcept override;

    // ============================ 测试脚本接口 ============================
    // 以下方法仅供测试构造场景; 与真实系统一致, 状态变化经事件队列可见.

    /// @brief 设置全局窗口安全区(所有窗口生效, 模拟移动端 insets 变化).
    void scriptSafeArea(SafeAreaInsets Insets) noexcept;

    /// @brief 设置全局软键盘遮挡区(所有窗口生效).
    void scriptKeyboardInsets(KeyboardInsets Insets) noexcept;

    /// @brief 设置模拟显示器 DPI(触发拓扑版本号递增 → 前端对账).
    void scriptMonitorDpi(float Scale) noexcept;

    /// @brief 设置模拟显示器区域(触发前端对账).
    void scriptMonitorBounds(Rectangle Bounds) noexcept;

    /// @brief 模拟显示器拔出(触发 MonitorDisconnected).
    void scriptDetachMonitor() noexcept;

    /// @brief 模拟显示器接入(触发 MonitorConnected).
    void scriptAttachMonitor() noexcept;

    /// @brief 递增显示器拓扑版本号, 手动触发一次前端对账.
    void scriptBumpMonitorRevision() noexcept;

    // ---- 字体脚本接口 ----

    /// @brief 设置系统字体集(枚举与匹配的数据源).
    void scriptSetFonts(std::vector<FontDescriptor> Fonts) noexcept;

    /// @brief 设置语言回退链(匹配失败与 fallbackChain 的候选).
    void scriptSetFontFallback(std::vector<FontMatchResult> Fallback) noexcept;

    /// @brief 递增字体库版本号(模拟安装/卸载字体, 触发 FontDatabaseChanged).
    void scriptBumpFontRevision() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> ImplPtr;
};

/**
 * @brief 创建模拟后端(测试).
 * @return 后端实例; 交给 AppInitDescriptor::Backend 使用.
 */
[[nodiscard]] std::unique_ptr<IApplicationBackend> createMockBackend();

} // namespace infra::platform
