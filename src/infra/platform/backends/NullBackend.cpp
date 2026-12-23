// NullBackend.cpp — headless 后端实现: 一切图形/输入事实为空, 行为幂等.

#include <infra/platform/backends/NullBackend.hpp>

#include <unordered_map>
#include <utility>

namespace infra::platform {

namespace {

/// @brief Null 窗口记录: 仅保留描述与可见性, 不产生任何系统对象.
struct NullWindowRecord {
    Rectangle Bounds;
    bool      Visible{false};
};

} // namespace

class NullBackend final : public IApplicationBackend {
public:
    NullBackend() {
        Capabilities.Backend = EBackendKind::Null;
        Capabilities.ApiVersion = 1;
    }

    [[nodiscard]] char const* getName() const noexcept override { return "null"; }

    [[nodiscard]] bool init(BackendContext const& Ctx) override {
        Context = Ctx;
        return true;
    }

    void shutdown() noexcept override {
        Windows.clear();
    }

    [[nodiscard]] AppCapabilities const& getCapabilities() const noexcept override {
        return Capabilities;
    }

    [[nodiscard]] char const* getBackendError() const noexcept override {
        return LastError.c_str();
    }

    void pumpNativeEvents(EPumpPolicy Policy, uint64_t TimeoutMicroseconds) noexcept override {
        (void)Policy;
        (void)TimeoutMicroseconds;  // headless: 无原生事件源
    }

    // ---- 窗口原语 ----

    [[nodiscard]] bool createNativeWindow(uint64_t Token, WindowDescriptor const& Desc) override {
        NullWindowRecord Record;
        Record.Bounds  = Desc.Bounds;
        Record.Visible = !Desc.InitiallyHidden;
        Windows.emplace(Token, Record);
        return true;
    }

    void destroyNativeWindow(uint64_t Token) noexcept override {
        Windows.erase(Token);
    }

    [[nodiscard]] bool setNativeWindowTitle(uint64_t Token, std::string_view Title) override {
        (void)Token; (void)Title;
        return true;
    }

    [[nodiscard]] bool setNativeWindowBounds(uint64_t Token, Rectangle Bounds) override {
        auto const Found = Windows.find(Token);
        if (Found == Windows.end()) {
            return false;
        }
        Found->second.Bounds = Bounds;
        return true;
    }

    [[nodiscard]] bool setNativeWindowMinimumSize(uint64_t Token, uint32_t Width, uint32_t Height) override {
        (void)Token; (void)Width; (void)Height;
        return true;
    }

    [[nodiscard]] bool setNativeWindowMaximumSize(uint64_t Token, uint32_t Width, uint32_t Height) override {
        (void)Token; (void)Width; (void)Height;
        return true;
    }

    [[nodiscard]] bool setNativeWindowResizable(uint64_t Token, bool Resizable) override {
        (void)Token; (void)Resizable;
        return true;
    }

    [[nodiscard]] bool setNativeWindowMinimizable(uint64_t Token, bool Minimizable) override {
        (void)Token; (void)Minimizable;
        return true;  // headless: 行为策略由前端执行
    }

    [[nodiscard]] bool setNativeWindowMaximizable(uint64_t Token, bool Maximizable) override {
        (void)Token; (void)Maximizable;
        return true;
    }

    [[nodiscard]] bool setNativeWindowClosable(uint64_t Token, bool Closable) override {
        (void)Token; (void)Closable;
        return true;
    }

    [[nodiscard]] bool setNativeWindowDecorated(uint64_t Token, bool Decorated) override {
        (void)Token; (void)Decorated;
        return true;
    }

    [[nodiscard]] bool setNativeWindowTransparent(uint64_t Token, bool Transparent) override {
        (void)Token; (void)Transparent;
        return true;  // headless: 空操作
    }

    [[nodiscard]] bool setNativeWindowFocusable(uint64_t Token, bool Focusable) override {
        (void)Token; (void)Focusable;
        return true;
    }

    [[nodiscard]] bool setNativeWindowModal(uint64_t Token, bool Modal) override {
        (void)Token; (void)Modal;
        return true;
    }

    [[nodiscard]] bool setNativeWindowOpacity(uint64_t Token, float Opacity) override {
        (void)Token; (void)Opacity;
        return true;
    }

    [[nodiscard]] bool setNativeWindowAspectRatio(uint64_t Token, float MinAspect,
                                                  float MaxAspect) override {
        (void)Token; (void)MinAspect; (void)MaxAspect;
        return true;
    }

    [[nodiscard]] bool setNativeWindowIcon(uint64_t Token, uint32_t Width, uint32_t Height,
                                           std::span<uint8_t const> Rgba) override {
        (void)Token; (void)Width; (void)Height; (void)Rgba;
        return true;  // headless: 空操作
    }

    [[nodiscard]] bool setNativeWindowShape(uint64_t Token, uint32_t Width, uint32_t Height,
                                            std::span<uint8_t const> Alpha) override {
        (void)Token; (void)Width; (void)Height; (void)Alpha;
        return true;
    }

    [[nodiscard]] bool setNativeWindowTaskbarProgress(uint64_t Token, float Progress) override {
        (void)Token; (void)Progress;
        return true;
    }

    [[nodiscard]] bool setNativeWindowMouseGrab(uint64_t Token, bool MouseGrab) override {
        (void)Token; (void)MouseGrab;
        return true;
    }

    [[nodiscard]] bool setNativeWindowKeyboardGrab(uint64_t Token, bool KeyboardGrab) override {
        (void)Token; (void)KeyboardGrab;
        return true;
    }

    [[nodiscard]] bool setNativeWindowRelativeMouseMode(uint64_t Token, bool Enabled) override {
        (void)Token; (void)Enabled;
        return true;
    }

    [[nodiscard]] bool setNativeWindowMouseRect(uint64_t Token, Rectangle Rect) override {
        (void)Token; (void)Rect;
        return true;
    }

    [[nodiscard]] bool setNativeWindowDarkTitlebar(uint64_t Token, bool DarkTitlebar) override {
        (void)Token; (void)DarkTitlebar;
        return true;
    }

    [[nodiscard]] bool setNativeWindowHitTest(uint64_t Token, WindowHitTestArea const& Area) override {
        (void)Token; (void)Area;
        return true;
    }

    [[nodiscard]] bool setNativeWindowAlwaysOnTop(uint64_t Token, bool AlwaysOnTop) override {
        (void)Token; (void)AlwaysOnTop;
        return true;
    }

    [[nodiscard]] bool setNativeWindowFullscreen(uint64_t Token, EFullscreenMode Mode,
                                                 uint64_t MonitorToken) override {
        (void)Token; (void)Mode; (void)MonitorToken;
        return true;  // headless: 全屏是空操作
    }

    [[nodiscard]] bool showNativeWindow(uint64_t Token) override {
        return setVisible(Token, true);
    }

    [[nodiscard]] bool hideNativeWindow(uint64_t Token) override {
        return setVisible(Token, false);
    }

    [[nodiscard]] bool minimizeNativeWindow(uint64_t Token) override {
        (void)Token;
        return true;
    }

    [[nodiscard]] bool maximizeNativeWindow(uint64_t Token) override {
        (void)Token;
        return true;
    }

    [[nodiscard]] bool restoreNativeWindow(uint64_t Token) override {
        (void)Token;
        return true;
    }

    [[nodiscard]] bool raiseNativeWindow(uint64_t Token) override {
        return setVisible(Token, true);
    }

    [[nodiscard]] WindowState queryNativeWindowState(uint64_t Token) const override {
        auto const Found = Windows.find(Token);
        if (Found == Windows.end()) {
            return {};
        }
        WindowState State;
        State.Bounds      = Found->second.Bounds;
        State.PixelWidth  = static_cast<uint32_t>(Found->second.Bounds.Width);
        State.PixelHeight = static_cast<uint32_t>(Found->second.Bounds.Height);
        State.DpiScale    = 1.0f;
        State.Visible     = Found->second.Visible;
        return State;
    }

    [[nodiscard]] SafeAreaInsets queryNativeSafeArea(uint64_t Token) const override {
        (void)Token;
        return {};
    }

    [[nodiscard]] KeyboardInsets queryNativeKeyboardInsets(uint64_t Token) const override {
        (void)Token;
        return {};
    }

    [[nodiscard]] NativeWindowHandle queryNativeWindowHandle(uint64_t Token) const override {
        (void)Token;
        NativeWindowHandle Handle;
        Handle.Backend = EBackendKind::Null;
        return Handle;
    }

    // ---- 显示器原语(headless: 无显示器) ----

    [[nodiscard]] std::vector<uint64_t> getNativeMonitorTokens() const override {
        return {};
    }

    [[nodiscard]] uint64_t getNativePrimaryMonitor() const override {
        return 0;
    }

    [[nodiscard]] uint64_t getNativeMonitorRevision() const noexcept override {
        return 0;
    }

    [[nodiscard]] uint64_t getNativeMonitorOfWindow(uint64_t WindowToken) const override {
        (void)WindowToken;
        return 0;
    }

    [[nodiscard]] MonitorProperties queryNativeMonitorProperties(uint64_t MonitorToken) const override {
        (void)MonitorToken;
        return {};
    }

    [[nodiscard]] std::vector<DisplayMode> queryNativeDisplayModes(uint64_t MonitorToken) const override {
        (void)MonitorToken;
        return {};
    }

    [[nodiscard]] bool setNativeDisplayMode(uint64_t MonitorToken, DisplayMode const& Mode) override {
        (void)MonitorToken; (void)Mode;
        return false;
    }

    // ---- 服务原语(headless: 剪贴板本地存储, 其余为空操作) ----

    [[nodiscard]] bool setNativeClipboardText(std::string_view Text) override {
        Clipboard.assign(Text);
        return true;
    }

    [[nodiscard]] std::string getNativeClipboardText() override {
        return Clipboard;
    }

    [[nodiscard]] bool hasNativeClipboardText() override {
        return !Clipboard.empty();
    }

    [[nodiscard]] bool startNativeTextInput(uint64_t WindowToken, Rectangle CaretRect) override {
        (void)WindowToken; (void)CaretRect;
        return false;  // headless 无输入法
    }

    [[nodiscard]] bool stopNativeTextInput(uint64_t WindowToken) override {
        (void)WindowToken;
        return false;
    }

    [[nodiscard]] bool isNativeTextInputActive(uint64_t WindowToken) const override {
        (void)WindowToken;
        return false;
    }

    [[nodiscard]] bool setNativeCaretRect(uint64_t WindowToken, Rectangle CaretRect) override {
        (void)WindowToken; (void)CaretRect;
        return false;
    }

    [[nodiscard]] bool showNativeCursor(bool Show) override {
        CursorVisible = Show;
        return true;
    }

    [[nodiscard]] bool isNativeCursorVisible() override {
        return CursorVisible;
    }

    [[nodiscard]] bool setNativeCursorShape(ECursorShape Shape) override {
        (void)Shape;
        return true;
    }

    [[nodiscard]] bool warpNativePointer(uint64_t WindowToken, int32_t X, int32_t Y) override {
        (void)WindowToken; (void)X; (void)Y;
        return false;
    }

    // ---- 字体原语(headless: 无字体能力) ----

    [[nodiscard]] std::vector<FontDescriptor> enumerateNativeFonts() override {
        return {};
    }

    [[nodiscard]] FontMatchResult matchNativeFont(FontMatchRequest const& Request) override {
        (void)Request;
        return {};
    }

    [[nodiscard]] std::vector<FontMatchResult> getNativeFontFallbackChain(std::string_view Language) override {
        (void)Language;
        return {};
    }

    [[nodiscard]] uint64_t getNativeFontRevision() const noexcept override {
        return 0;
    }

private:
    [[nodiscard]] bool setVisible(uint64_t Token, bool Visible) {
        auto const Found = Windows.find(Token);
        if (Found == Windows.end()) {
            return false;
        }
        Found->second.Visible = Visible;
        return true;
    }

    BackendContext                       Context;
    AppCapabilities                      Capabilities;
    std::string                          LastError;
    std::unordered_map<uint64_t, NullWindowRecord> Windows;
    std::string                          Clipboard;
    bool                                 CursorVisible{true};
};

std::unique_ptr<IApplicationBackend> createNullBackend() {
    return std::make_unique<NullBackend>();
}

} // namespace infra::platform
