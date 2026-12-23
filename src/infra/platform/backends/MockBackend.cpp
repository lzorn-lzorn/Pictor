// MockBackend.cpp — 可脚本化模拟后端实现: 状态跟踪 + 模拟事件投递.
//
// 行为契约(与真实系统一致): 窗口状态变化(移动/缩放/焦点)经 Ctx.Poster
// 投递事件; 显示器拓扑变化只递增版本号, 由前端对账后发出事件.

#include <infra/platform/backends/MockBackend.hpp>

#include <cstdlib>
#include <unordered_map>
#include <utility>

namespace infra::platform {

namespace {

/// @brief 模拟显示器 token(恒定, 稳定标识).
constexpr uint64_t MockMonitorToken = 1;

/// @brief 模拟窗口记录.
struct MockWindowRecord {
    Rectangle      Bounds;
    bool           Visible{false};
    bool           Focused{false};
    bool           Minimized{false};
    bool           Maximized{false};
    EFullscreenMode Fullscreen{EFullscreenMode::Windowed};
    std::string    Title;
    // 窗口能力属性(模拟后端全量支持, 供前端策略/能力测试).
    bool           Resizable{true};
    bool           Minimizable{true};
    bool           Maximizable{true};
    bool           Closable{true};
    bool           Decorated{true};
    bool           Transparent{false};
    bool           Focusable{true};
    bool           Modal{false};
    // 数据型属性.
    float          Opacity{1.0f};
    float          MinAspect{0.0f};
    float          MaxAspect{0.0f};
    uint32_t       IconWidth{0};       // 最近一次图标的尺寸(内容不保留)
    uint32_t       IconHeight{0};
    uint32_t       ShapeWidth{0};      // 最近一次形状遮罩的尺寸
    uint32_t       ShapeHeight{0};
    float          TaskbarProgress{-1.0f};
    Rectangle      MouseRect{};        // 空 = 未限制
    bool           DarkTitlebar{false};
    WindowHitTestArea HitTestArea;
};

} // namespace

struct MockBackend::Impl {
    BackendContext Context;
    AppCapabilities Capabilities;
    std::string     LastError;

    std::unordered_map<uint64_t, MockWindowRecord> Windows;

    bool           MonitorAttached{true};
    Rectangle      MonitorBounds{0, 0, 1920, 1080};
    float          MonitorDpi{1.0f};
    uint64_t       MonitorRevision{0};

    SafeAreaInsets  SafeArea;
    KeyboardInsets  Keyboard;

    std::vector<FontDescriptor>  Fonts;      // 脚本化字体集
    std::vector<FontMatchResult> FontFallback;  // 脚本化回退链
    uint64_t       FontRevision{0};

    std::string Clipboard;
    bool        CursorVisible{true};

    /// @brief 把窗口级事件投递给前端(带正确 Window 引用).
    void postWindowEvent(uint64_t Token, EEventType Type) {
        if (!Context.Poster || !Context.WindowResolver) {
            return;
        }
        WindowRef const Ref = Context.WindowResolver->resolveWindowToken(Token);
        if (Ref == InvalidWindow) {
            return;
        }
        PlatformEvent Event;
        Event.Type   = Type;
        Event.Window = Ref;
        (void)Context.Poster->post(std::move(Event));
    }
};

MockBackend::MockBackend() noexcept
    : ImplPtr(std::make_unique<Impl>()) {
    ImplPtr->Capabilities.Backend    = EBackendKind::Mock;
    ImplPtr->Capabilities.ApiVersion = 1;
    ImplPtr->Capabilities.MultiWindow   = true;
    ImplPtr->Capabilities.PerMonitorDpi = true;
    ImplPtr->Capabilities.SafeAreaInsets    = true;
    ImplPtr->Capabilities.KeyboardInsets    = true;
    ImplPtr->Capabilities.PointerWarp       = true;
    ImplPtr->Capabilities.Touch             = true;
    ImplPtr->Capabilities.Pen               = true;
    ImplPtr->Capabilities.MultiTouch        = true;
    ImplPtr->Capabilities.SuspendResume     = true;
    ImplPtr->Capabilities.FontEnumeration   = true;
    ImplPtr->Capabilities.FontMatching      = true;
    ImplPtr->Capabilities.FontFallbackChain = true;
    ImplPtr->Capabilities.VariableFonts     = true;
    ImplPtr->Capabilities.WindowButtonControl = true;
    ImplPtr->Capabilities.TransparentWindow   = true;
    ImplPtr->Capabilities.WindowModal         = true;
    ImplPtr->Capabilities.WindowHitTestRegions = true;
    ImplPtr->Capabilities.WindowShaped        = true;
    ImplPtr->Capabilities.WindowDarkTitlebar  = true;
    ImplPtr->Capabilities.WindowTaskbarProgress = true;
}

MockBackend::~MockBackend() = default;

bool MockBackend::init(BackendContext const& Ctx) {
    ImplPtr->Context = Ctx;
    return true;
}

void MockBackend::shutdown() noexcept {
    ImplPtr->Windows.clear();
}

AppCapabilities const& MockBackend::getCapabilities() const noexcept {
    return ImplPtr->Capabilities;
}

char const* MockBackend::getBackendError() const noexcept {
    return ImplPtr->LastError.c_str();
}

void MockBackend::pumpNativeEvents(EPumpPolicy Policy, uint64_t TimeoutMicroseconds) noexcept {
    (void)Policy;
    (void)TimeoutMicroseconds;  // 模拟后端无原生事件源, 事件全部经 post 注入
}

bool MockBackend::createNativeWindow(uint64_t Token, WindowDescriptor const& Desc) {
    MockWindowRecord Record;
    Record.Bounds  = Desc.Bounds;
    Record.Visible = !Desc.InitiallyHidden;
    Record.Title   = Desc.Title;
    Record.Resizable     = Desc.Resizable;
    Record.Minimizable   = Desc.Minimizable;
    Record.Maximizable   = Desc.Maximizable;
    Record.Closable      = Desc.Closable;
    Record.Decorated     = Desc.Decorated && !Desc.Borderless;
    Record.Transparent   = Desc.Transparent;
    Record.Focusable     = Desc.Focusable;
    Record.Modal         = Desc.Modal;
    Record.Opacity       = Desc.Opacity;
    Record.MinAspect     = Desc.MinAspect;
    Record.MaxAspect     = Desc.MaxAspect;
    ImplPtr->Windows.emplace(Token, std::move(Record));
    return true;
}

void MockBackend::destroyNativeWindow(uint64_t Token) noexcept {
    ImplPtr->Windows.erase(Token);
}

bool MockBackend::setNativeWindowTitle(uint64_t Token, std::string_view Title) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Title.assign(Title);
    return true;
}

bool MockBackend::setNativeWindowBounds(uint64_t Token, Rectangle Bounds) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    MockWindowRecord &Record = Found->second;
    bool const Moved   = Record.Bounds.X != Bounds.X || Record.Bounds.Y != Bounds.Y;
    bool const Resized = Record.Bounds.Width != Bounds.Width || Record.Bounds.Height != Bounds.Height;
    Record.Bounds = Bounds;
    if (Resized) {
        ImplPtr->postWindowEvent(Token, EEventType::WindowResized);
    }
    if (Moved) {
        ImplPtr->postWindowEvent(Token, EEventType::WindowMoved);
    }
    return true;
}

bool MockBackend::setNativeWindowMinimumSize(uint64_t Token, uint32_t Width, uint32_t Height) {
    (void)Token; (void)Width; (void)Height;
    return true;
}

bool MockBackend::setNativeWindowMaximumSize(uint64_t Token, uint32_t Width, uint32_t Height) {
    (void)Token; (void)Width; (void)Height;
    return true;
}

bool MockBackend::setNativeWindowResizable(uint64_t Token, bool Resizable) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Resizable = Resizable;
    return true;
}

bool MockBackend::setNativeWindowMinimizable(uint64_t Token, bool Minimizable) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Minimizable = Minimizable;
    return true;
}

bool MockBackend::setNativeWindowMaximizable(uint64_t Token, bool Maximizable) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Maximizable = Maximizable;
    return true;
}

bool MockBackend::setNativeWindowClosable(uint64_t Token, bool Closable) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Closable = Closable;
    return true;
}

bool MockBackend::setNativeWindowDecorated(uint64_t Token, bool Decorated) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Decorated = Decorated;
    return true;
}

bool MockBackend::setNativeWindowTransparent(uint64_t Token, bool Transparent) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Transparent = Transparent;
    return true;
}

bool MockBackend::setNativeWindowFocusable(uint64_t Token, bool Focusable) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Focusable = Focusable;
    return true;
}

bool MockBackend::setNativeWindowModal(uint64_t Token, bool Modal) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Modal = Modal;
    return true;
}

bool MockBackend::setNativeWindowOpacity(uint64_t Token, float Opacity) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Opacity = Opacity;
    return true;
}

bool MockBackend::setNativeWindowAspectRatio(uint64_t Token, float MinAspect, float MaxAspect) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.MinAspect = MinAspect;
    Found->second.MaxAspect = MaxAspect;
    return true;
}

bool MockBackend::setNativeWindowIcon(uint64_t Token, uint32_t Width, uint32_t Height,
                                      std::span<uint8_t const> Rgba) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    if (Width == 0 || Height == 0 || Rgba.size() < static_cast<size_t>(Width) * Height * 4) {
        return false;
    }
    Found->second.IconWidth = Width;
    Found->second.IconHeight = Height;
    return true;
}

bool MockBackend::setNativeWindowShape(uint64_t Token, uint32_t Width, uint32_t Height,
                                       std::span<uint8_t const> Alpha) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    if (Width == 0 || Height == 0 || Alpha.size() < static_cast<size_t>(Width) * Height) {
        return false;
    }
    Found->second.ShapeWidth = Width;
    Found->second.ShapeHeight = Height;
    return true;
}

bool MockBackend::setNativeWindowTaskbarProgress(uint64_t Token, float Progress) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.TaskbarProgress = Progress;
    return true;
}

bool MockBackend::setNativeWindowMouseGrab(uint64_t Token, bool MouseGrab) {
    (void)Token; (void)MouseGrab;
    return ImplPtr->Windows.find(Token) != ImplPtr->Windows.end();
}

bool MockBackend::setNativeWindowKeyboardGrab(uint64_t Token, bool KeyboardGrab) {
    (void)Token; (void)KeyboardGrab;
    return ImplPtr->Windows.find(Token) != ImplPtr->Windows.end();
}

bool MockBackend::setNativeWindowRelativeMouseMode(uint64_t Token, bool Enabled) {
    (void)Token; (void)Enabled;
    return ImplPtr->Windows.find(Token) != ImplPtr->Windows.end();
}

bool MockBackend::setNativeWindowMouseRect(uint64_t Token, Rectangle Rect) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.MouseRect = Rect;
    return true;
}

bool MockBackend::setNativeWindowDarkTitlebar(uint64_t Token, bool DarkTitlebar) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.DarkTitlebar = DarkTitlebar;
    return true;
}

bool MockBackend::setNativeWindowHitTest(uint64_t Token, WindowHitTestArea const& Area) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.HitTestArea = Area;
    return true;
}

bool MockBackend::setNativeWindowAlwaysOnTop(uint64_t Token, bool AlwaysOnTop) {
    (void)Token; (void)AlwaysOnTop;
    return true;
}

bool MockBackend::setNativeWindowFullscreen(uint64_t Token, EFullscreenMode Mode,
                                            uint64_t MonitorToken) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    (void)MonitorToken;
    Found->second.Fullscreen = Mode;
    return true;
}

bool MockBackend::showNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Visible = true;
    ImplPtr->postWindowEvent(Token, EEventType::WindowShown);
    return true;
}

bool MockBackend::hideNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Visible = false;
    ImplPtr->postWindowEvent(Token, EEventType::WindowHidden);
    return true;
}

bool MockBackend::minimizeNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Minimized = true;
    ImplPtr->postWindowEvent(Token, EEventType::WindowMinimized);
    return true;
}

bool MockBackend::maximizeNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Maximized = true;
    ImplPtr->postWindowEvent(Token, EEventType::WindowMaximized);
    return true;
}

bool MockBackend::restoreNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Minimized = false;
    Found->second.Maximized = false;
    ImplPtr->postWindowEvent(Token, EEventType::WindowRestored);
    return true;
}

bool MockBackend::raiseNativeWindow(uint64_t Token) {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return false;
    }
    Found->second.Visible = true;
    Found->second.Focused = true;
    ImplPtr->postWindowEvent(Token, EEventType::WindowFocusGained);
    return true;
}

WindowState MockBackend::queryNativeWindowState(uint64_t Token) const {
    auto const Found = ImplPtr->Windows.find(Token);
    if (Found == ImplPtr->Windows.end()) {
        return {};
    }
    MockWindowRecord const& Record = Found->second;
    WindowState State;
    State.Bounds      = Record.Bounds;
    State.PixelWidth  = static_cast<uint32_t>(Record.Bounds.Width);
    State.PixelHeight = static_cast<uint32_t>(Record.Bounds.Height);
    State.DpiScale    = 1.0f;
    State.Visible     = Record.Visible;
    State.Focused     = Record.Focused;
    State.Minimized   = Record.Minimized;
    State.Maximized   = Record.Maximized;
    State.Fullscreen  = Record.Fullscreen != EFullscreenMode::Windowed;
    return State;
}

SafeAreaInsets MockBackend::queryNativeSafeArea(uint64_t Token) const {
    (void)Token;
    return ImplPtr->SafeArea;
}

KeyboardInsets MockBackend::queryNativeKeyboardInsets(uint64_t Token) const {
    (void)Token;
    return ImplPtr->Keyboard;
}

NativeWindowHandle MockBackend::queryNativeWindowHandle(uint64_t Token) const {
    (void)Token;
    NativeWindowHandle Handle;
    Handle.Backend = EBackendKind::Mock;
    return Handle;
}

std::vector<uint64_t> MockBackend::getNativeMonitorTokens() const {
    std::vector<uint64_t> Tokens;
    if (ImplPtr->MonitorAttached) {
        Tokens.push_back(MockMonitorToken);
    }
    return Tokens;
}

uint64_t MockBackend::getNativePrimaryMonitor() const {
    return ImplPtr->MonitorAttached ? MockMonitorToken : 0;
}

uint64_t MockBackend::getNativeMonitorRevision() const noexcept {
    return ImplPtr->MonitorRevision;
}

uint64_t MockBackend::getNativeMonitorOfWindow(uint64_t WindowToken) const {
    (void)WindowToken;
    return ImplPtr->MonitorAttached ? MockMonitorToken : 0;
}

MonitorProperties MockBackend::queryNativeMonitorProperties(uint64_t MonitorToken) const {
    if (MonitorToken != MockMonitorToken || !ImplPtr->MonitorAttached) {
        return {};
    }
    MonitorProperties Props;
    Props.Bounds    = ImplPtr->MonitorBounds;
    Props.WorkArea  = ImplPtr->MonitorBounds;
    Props.DpiScale  = ImplPtr->MonitorDpi;
    Props.RefreshHz = 60;
    Props.Primary   = true;
    Props.Name      = "Mock Display 0";
    return Props;
}

std::vector<DisplayMode> MockBackend::queryNativeDisplayModes(uint64_t MonitorToken) const {
    if (MonitorToken != MockMonitorToken) {
        return {};
    }
    return {DisplayMode{static_cast<uint32_t>(ImplPtr->MonitorBounds.Width),
                        static_cast<uint32_t>(ImplPtr->MonitorBounds.Height), 60}};
}

bool MockBackend::setNativeDisplayMode(uint64_t MonitorToken, DisplayMode const& Mode) {
    (void)MonitorToken; (void)Mode;
    return true;
}

bool MockBackend::setNativeClipboardText(std::string_view Text) {
    ImplPtr->Clipboard.assign(Text);
    return true;
}

std::string MockBackend::getNativeClipboardText() {
    return ImplPtr->Clipboard;
}

bool MockBackend::hasNativeClipboardText() {
    return !ImplPtr->Clipboard.empty();
}

bool MockBackend::startNativeTextInput(uint64_t WindowToken, Rectangle CaretRect) {
    (void)WindowToken; (void)CaretRect;
    return false;  // Mock 不支持 IME(能力标志 Ime=false)
}

bool MockBackend::stopNativeTextInput(uint64_t WindowToken) {
    (void)WindowToken;
    return false;
}

bool MockBackend::isNativeTextInputActive(uint64_t WindowToken) const {
    (void)WindowToken;
    return false;
}

bool MockBackend::setNativeCaretRect(uint64_t WindowToken, Rectangle CaretRect) {
    (void)WindowToken; (void)CaretRect;
    return false;
}

bool MockBackend::showNativeCursor(bool Show) {
    ImplPtr->CursorVisible = Show;
    return true;
}

bool MockBackend::isNativeCursorVisible() {
    return ImplPtr->CursorVisible;
}

bool MockBackend::setNativeCursorShape(ECursorShape Shape) {
    (void)Shape;
    return true;
}

bool MockBackend::warpNativePointer(uint64_t WindowToken, int32_t X, int32_t Y) {
    (void)WindowToken; (void)X; (void)Y;
    return true;
}

// ============================ 字体原语 =====================================

std::vector<FontDescriptor> MockBackend::enumerateNativeFonts() {
    return ImplPtr->Fonts;
}

FontMatchResult MockBackend::matchNativeFont(FontMatchRequest const& Request) {
    // 朴素匹配(与真实系统行为同构): 家族精确 → 最近字重 + 斜体优先;
    // 家族缺失 → 回退链首项.
    FontDescriptor const* Best = nullptr;
    uint32_t BestDistance = UINT32_MAX;
    for (FontDescriptor const& Font : ImplPtr->Fonts) {
        if (Font.FamilyName != Request.FamilyName) {
            continue;
        }
        uint32_t const WeightDistance =
            Request.Weight == 0 ? 0u
                                : static_cast<uint32_t>(std::abs(
                                      static_cast<int>(Font.Weight) - static_cast<int>(Request.Weight)));
        uint32_t const ItalicPenalty = Font.Italic == Request.Italic ? 0u : 400u;
        uint32_t const Distance = WeightDistance + ItalicPenalty;
        if (Distance < BestDistance) {
            BestDistance = Distance;
            Best = &Font;
        }
    }
    if (Best) {
        FontMatchResult Result;
        Result.Font = *Best;
        Result.IsFallback = false;
        return Result;
    }
    return ImplPtr->FontFallback.empty() ? FontMatchResult{} : ImplPtr->FontFallback.front();
}

std::vector<FontMatchResult> MockBackend::getNativeFontFallbackChain(std::string_view Language) {
    (void)Language;
    return ImplPtr->FontFallback;
}

uint64_t MockBackend::getNativeFontRevision() const noexcept {
    return ImplPtr->FontRevision;
}

void MockBackend::scriptSafeArea(SafeAreaInsets Insets) noexcept {
    ImplPtr->SafeArea = Insets;
}

void MockBackend::scriptKeyboardInsets(KeyboardInsets Insets) noexcept {
    ImplPtr->Keyboard = Insets;
}

void MockBackend::scriptMonitorDpi(float Scale) noexcept {
    ImplPtr->MonitorDpi = Scale;
    scriptBumpMonitorRevision();
}

void MockBackend::scriptMonitorBounds(Rectangle Bounds) noexcept {
    ImplPtr->MonitorBounds = Bounds;
    scriptBumpMonitorRevision();
}

void MockBackend::scriptDetachMonitor() noexcept {
    ImplPtr->MonitorAttached = false;
    scriptBumpMonitorRevision();
}

void MockBackend::scriptAttachMonitor() noexcept {
    ImplPtr->MonitorAttached = true;
    scriptBumpMonitorRevision();
}

void MockBackend::scriptBumpMonitorRevision() noexcept {
    ++ImplPtr->MonitorRevision;
}

void MockBackend::scriptSetFonts(std::vector<FontDescriptor> Fonts) noexcept {
    ImplPtr->Fonts = std::move(Fonts);
}

void MockBackend::scriptSetFontFallback(std::vector<FontMatchResult> Fallback) noexcept {
    ImplPtr->FontFallback = std::move(Fallback);
}

void MockBackend::scriptBumpFontRevision() noexcept {
    ++ImplPtr->FontRevision;
}

std::unique_ptr<IApplicationBackend> createMockBackend() {
    return std::make_unique<MockBackend>();
}

} // namespace infra::platform
