// SDL3Backend.cpp — SDL3 底座后端实现: 原生调用 + 原生事件翻译.
//
// 本文件是"平台相关事实"的边界: SDL 头只出现在这里; 翻译出的 PlatformEvent
// 词汇与任何原生句柄均不越过 EventPoster 边界. 事件翻译覆盖:
//   应用级(退出/前后台/低内存) / 窗口级(移动/缩放/像素/DPI/焦点/全屏
//   生命周期/进出) / 显示器级(拓扑变化 → 版本号递增, 前端对账发事件) /
//   设备级(键盘/鼠标/手柄热插拔) / 输入(键盘/文本/IME 组合/鼠标/多点触摸).
//
// 安全区: SDL 3.2+ 的 SDL_GetWindowSafeArea 在移动端给出刘海/系统栏避让区,
// 桌面端等价于窗口区域(折算 insets 为零), 安全区变化以 SafeAreaChanged 事件
// 上报; 软键盘遮挡暂不产生(桌面语义恒零), 由未来的原生移动后端上报.

#include <infra/platform/backends/SDL3Backend.hpp>
#include <infra/platform/font/IFontProvider.hpp>

#include <SDL3/SDL.h>
#if defined(SDL_PLATFORM_MACOS)
#    include <SDL3/SDL_metal.h>
#endif
#if defined(SDL_PLATFORM_WINDOWS)
#    include <windows.h>   // 窗口按钮开关(GWL_STYLE / GetSystemMenu / SC_CLOSE)
#endif

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>

namespace infra::platform {

namespace {

// ---- 键位映射(SDL 键码 → 平台无关键位 EKey; 引擎/游戏只消费 EKey) ----

[[nodiscard]] EKey mapSdlKey(uint32_t Key) noexcept {
    // 字母/数字键: SDLK_a..z = 'a'..'z', SDLK_0..9 = '0'..'9'(ASCII 值)。
    if (Key >= 'a' && Key <= 'z') {
        return static_cast<EKey>(static_cast<uint8_t>(EKey::A) + (Key - 'a'));
    }
    if (Key >= 'A' && Key <= 'Z') {
        return static_cast<EKey>(static_cast<uint8_t>(EKey::A) + (Key - 'A'));
    }
    if (Key >= '0' && Key <= '9') {
        return static_cast<EKey>(static_cast<uint8_t>(EKey::Num0) + (Key - '0'));
    }
    switch (Key) {
        case SDLK_SPACE:     return EKey::Space;
        case SDLK_RETURN:    return EKey::Enter;
        case SDLK_ESCAPE:    return EKey::Escape;
        case SDLK_TAB:       return EKey::Tab;
        case SDLK_BACKSPACE: return EKey::Backspace;
        case SDLK_LSHIFT:    return EKey::ShiftLeft;
        case SDLK_RSHIFT:    return EKey::ShiftRight;
        case SDLK_LCTRL:     return EKey::ControlLeft;
        case SDLK_RCTRL:     return EKey::ControlRight;
        case SDLK_LALT:      return EKey::AltLeft;
        case SDLK_RALT:      return EKey::AltRight;
        case SDLK_UP:        return EKey::Up;
        case SDLK_DOWN:      return EKey::Down;
        case SDLK_LEFT:      return EKey::Left;
        case SDLK_RIGHT:     return EKey::Right;
        default:             return EKey::None;
    }
}

// ---- 游标形状映射(ECursorShape → SDL_SystemCursor) ----

[[nodiscard]] SDL_SystemCursor toSdlCursor(ECursorShape Shape) noexcept {
    switch (Shape) {
        case ECursorShape::Arrow:                  return SDL_SYSTEM_CURSOR_DEFAULT;
        case ECursorShape::IBeam:                  return SDL_SYSTEM_CURSOR_TEXT;
        case ECursorShape::Hand:                   return SDL_SYSTEM_CURSOR_POINTER;
        case ECursorShape::ResizeHorizontal:       return SDL_SYSTEM_CURSOR_EW_RESIZE;
        case ECursorShape::ResizeVertical:         return SDL_SYSTEM_CURSOR_NS_RESIZE;
        case ECursorShape::ResizeDiagonalForward:  return SDL_SYSTEM_CURSOR_NESW_RESIZE;
        case ECursorShape::ResizeDiagonalBackward: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
        case ECursorShape::Crosshair:              return SDL_SYSTEM_CURSOR_CROSSHAIR;
        case ECursorShape::Wait:                   return SDL_SYSTEM_CURSOR_WAIT;
        case ECursorShape::NotAllowed:             return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
        case ECursorShape::SizeAll:                return SDL_SYSTEM_CURSOR_MOVE;
    }
    return SDL_SYSTEM_CURSOR_DEFAULT;
}

/// @brief infra::Rectangle → SDL_Rect(均为 {x, y, w, h} 布局).
[[nodiscard]] SDL_Rect toSdlRect(Rectangle const& Rect) noexcept {
    return SDL_Rect{Rect.X, Rect.Y, Rect.Width, Rect.Height};
}

} // namespace

class SDL3Backend final : public IApplicationBackend {
public:
    SDL3Backend() {
        Capabilities.Backend    = EBackendKind::SDL3;
        Capabilities.ApiVersion = 1;
        Capabilities.MultiWindow   = true;
        Capabilities.PerMonitorDpi = true;
        Capabilities.Hdr           = true;
        Capabilities.Ime           = true;
        Capabilities.PointerWarp   = true;
        Capabilities.Touch         = true;
        Capabilities.MultiTouch    = true;
        Capabilities.NativePump    = true;
        // SDL 3.2+ 支持窗口安全区上报(SDL_GetWindowSafeArea): 移动端为
        // 刘海/系统栏避让区, 桌面端等价于窗口区域(折算出的 insets 为零).
        Capabilities.SafeAreaInsets = true;
        // 字体发现与窗口后端解耦: 能力由平台字体提供者决定
        // (macOS=CoreText; Windows=注册表枚举; 其余平台为 Null 占位,
        // 待 fontconfig 提供者落地后补齐).
        FontProvider = createNativeFontProvider();
        FontProviderCapabilities const FontCaps = FontProvider->capabilities();
        Capabilities.FontEnumeration   = FontCaps.Enumeration;
        Capabilities.FontMatching      = FontCaps.Matching;
        Capabilities.FontFallbackChain = FontCaps.FallbackChain;
        Capabilities.VariableFonts     = FontCaps.VariableFonts;
        // 窗口能力: 透明窗口/原生模态为 SDL3 通用能力; 最小化/最大化/关闭
        // 按钮的原生开关当前仅 Windows 路径实现(GWL_STYLE/SC_CLOSE).
        Capabilities.TransparentWindow = true;
        Capabilities.WindowModal       = true;
        Capabilities.WindowHitTestRegions = true;   // SDL_SetWindowHitTest
        Capabilities.WindowShaped      = true;      // SDL_SetWindowShape(需透明窗口)
#if defined(SDL_PLATFORM_WINDOWS)
        Capabilities.WindowButtonControl = true;
#endif
    }

    ~SDL3Backend() override = default;

    // ============================ 生命周期 =================================

    [[nodiscard]] char const* getName() const noexcept override { return "sdl3"; }

    [[nodiscard]] bool init(BackendContext const& Ctx) override {
        Context = Ctx;
        // SDL_Init 自带引用计数, 与引擎内其他 SDL 使用者可安全共存.
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
            setBackendError(std::string("SDL_Init 失败: ") + SDL_GetError());
            return false;
        }
        return true;
    }

    void shutdown() noexcept override {
        for (auto const& [Shape, Cursor] : CursorCache) {
            (void)Shape;
            SDL_DestroyCursor(Cursor);
        }
        CursorCache.clear();
#if defined(SDL_PLATFORM_MACOS)
        for (auto const& [Token, View] : MetalViews) {
            (void)Token;
            SDL_Metal_DestroyView(View);
        }
        MetalViews.clear();
#endif
        WindowIdToToken.clear();
        TokenToWindow.clear();
        SDL_Quit();
    }

    [[nodiscard]] AppCapabilities const& getCapabilities() const noexcept override {
        return Capabilities;
    }

    [[nodiscard]] char const* getBackendError() const noexcept override {
        return LastError.c_str();
    }

    // ============================ 消息泵 ===================================

    void pumpNativeEvents(EPumpPolicy Policy, uint64_t TimeoutMicroseconds) noexcept override {
        SDL_PumpEvents();
        SDL_Event Event;
        switch (Policy) {
            case EPumpPolicy::Poll: {
                while (SDL_PollEvent(&Event)) {
                    translate(Event);
                }
                break;
            }
            case EPumpPolicy::Wait: {
                if (SDL_WaitEventTimeout(&Event, -1)) {
                    translate(Event);
                }
                break;
            }
            case EPumpPolicy::WaitTimeout: {
                // windows.h 定义 min/max 宏: 括号化抑制宏展开(评审外基础修复)。
                uint64_t const Milliseconds = (std::min<uint64_t>)(
                    TimeoutMicroseconds / 1000, (std::numeric_limits<int32_t>::max)());
                if (SDL_WaitEventTimeout(&Event, static_cast<int32_t>(Milliseconds))) {
                    translate(Event);
                }
                break;
            }
        }
    }

    // ============================ 窗口原语 =================================

    [[nodiscard]] bool createNativeWindow(uint64_t Token, WindowDescriptor const& Desc) override {
        SDL_WindowFlags Flags = SDL_WINDOW_VULKAN;  // 当前唯一渲染后端为 Vulkan
        if (Desc.Resizable) {
            Flags |= SDL_WINDOW_RESIZABLE;
        }
        if (Desc.Borderless || !Desc.Decorated) {
            Flags |= SDL_WINDOW_BORDERLESS;
        }
        if (Desc.Transparent) {
            Flags |= SDL_WINDOW_TRANSPARENT;   // 仅创建期可设
        }
        if (!Desc.Focusable) {
            Flags |= SDL_WINDOW_NOT_FOCUSABLE;
        }
        if (Desc.Modal) {
            Flags |= SDL_WINDOW_MODAL;
        }
        switch (Desc.WindowType) {
            case EWindowType::Popup:
                Flags |= SDL_WINDOW_POPUP_MENU;   // 原生弹层(不抢焦点)
                break;
            case EWindowType::Tooltip:
                Flags |= SDL_WINDOW_TOOLTIP;      // 工具提示(不接收焦点)
                break;
            default:
                break;
        }
        if (Desc.AlwaysOnTop) {
            Flags |= SDL_WINDOW_ALWAYS_ON_TOP;
        }
        if (Desc.HighDpi) {
            Flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
        }
#if defined(SDL_PLATFORM_MACOS)
        // macOS: 原生句柄是 CAMetalLayer(VK_EXT_metal_surface), 需要为窗口
        // 附加 SDL 管理的 Metal 视图. SDL_WINDOW_METAL 与 SDL_WINDOW_VULKAN
        // 互斥(SDL_CreateWindow 会报冲突), 因此保留 VULKAN 标志、在创建后经
        // SDL_Metal_CreateView 转换 —— SDL 内部会把窗口切换为 Metal 视图并
        // 卸载其自有的 Vulkan 库(本后端从不加载它, 无副作用). 视图须在窗口
        // 显示前创建, 故先以 HIDDEN 创建, 建视图后再按需显示.
        bool const ShowAfterCreate = !Desc.InitiallyHidden;
        Flags |= SDL_WINDOW_HIDDEN;
#else
        bool const ShowAfterCreate = false;
        if (Desc.InitiallyHidden) {
            Flags |= SDL_WINDOW_HIDDEN;
        }
#endif

        SDL_Window *Window = SDL_CreateWindow(Desc.Title.c_str(),
                                              Desc.Bounds.Width, Desc.Bounds.Height, Flags);
        if (!Window) {
            setBackendError(std::string("SDL_CreateWindow 失败: ") + SDL_GetError());
            return false;
        }
        TokenToWindow.emplace(Token, Window);
        WindowIdToToken.emplace(SDL_GetWindowID(Window), Token);

#if defined(SDL_PLATFORM_MACOS)
        SDL_MetalView const MetalView = SDL_Metal_CreateView(Window);
        if (!MetalView) {
            setBackendError(std::string("SDL_Metal_CreateView 失败: ") + SDL_GetError());
            SDL_WindowID const WindowId = SDL_GetWindowID(Window);
            SDL_DestroyWindow(Window);
            TokenToWindow.erase(Token);
            WindowIdToToken.erase(WindowId);
            return false;
        }
        MetalViews.emplace(Token, MetalView);
        if (ShowAfterCreate) {
            SDL_ShowWindow(Window);
        }
#endif

        if (!Desc.UseDefaultPosition) {
            SDL_SetWindowPosition(Window, Desc.Bounds.X, Desc.Bounds.Y);
        }
        if (Desc.MinWidth != 0 || Desc.MinHeight != 0) {
            SDL_SetWindowMinimumSize(Window,
                static_cast<int>(Desc.MinWidth), static_cast<int>(Desc.MinHeight));
        }
        if (Desc.MaxWidth != 0 || Desc.MaxHeight != 0) {
            SDL_SetWindowMaximumSize(Window,
                static_cast<int>(Desc.MaxWidth), static_cast<int>(Desc.MaxHeight));
        }
        // 创建期数据型属性(创建后应用).
        if (Desc.Opacity != 1.0f) {
            SDL_SetWindowOpacity(Window, Desc.Opacity);
        }
        if (Desc.MinAspect > 0.0f || Desc.MaxAspect > 0.0f) {
            SDL_SetWindowAspectRatio(Window, Desc.MinAspect, Desc.MaxAspect);
        }
        return true;
    }

    void destroyNativeWindow(uint64_t Token) noexcept override {
        auto const Found = TokenToWindow.find(Token);
        if (Found == TokenToWindow.end()) {
            return;
        }
#if defined(SDL_PLATFORM_MACOS)
        // Metal 视图必须先于窗口销毁(SDL_Metal_DestroyView 契约)
        auto const ViewIt = MetalViews.find(Token);
        if (ViewIt != MetalViews.end()) {
            SDL_Metal_DestroyView(ViewIt->second);
            MetalViews.erase(ViewIt);
        }
#endif
        SDL_DestroyWindow(Found->second);
        TokenToWindow.erase(Found);
        HitTestAreas.erase(Token);
        // WindowIdToToken 中的残留条目随窗口销毁自然失效, 惰性清理
        for (auto It = WindowIdToToken.begin(); It != WindowIdToToken.end();) {
            if (It->second == Token) {
                It = WindowIdToToken.erase(It);
            } else {
                ++It;
            }
        }
    }

    [[nodiscard]] bool setNativeWindowTitle(uint64_t Token, std::string_view Title) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowTitle(Window, std::string(Title).c_str());
    }

    [[nodiscard]] bool setNativeWindowBounds(uint64_t Token, Rectangle Bounds) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        bool const Moved = SDL_SetWindowPosition(Window, Bounds.X, Bounds.Y);
        bool const Sized = SDL_SetWindowSize(Window, Bounds.Width, Bounds.Height);
        return Moved && Sized;
    }

    [[nodiscard]] bool setNativeWindowMinimumSize(uint64_t Token, uint32_t Width, uint32_t Height) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowMinimumSize(Window, static_cast<int>(Width), static_cast<int>(Height));
    }

    [[nodiscard]] bool setNativeWindowMaximumSize(uint64_t Token, uint32_t Width, uint32_t Height) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowMaximumSize(Window, static_cast<int>(Width), static_cast<int>(Height));
    }

    [[nodiscard]] bool setNativeWindowResizable(uint64_t Token, bool Resizable) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowResizable(Window, Resizable);
    }

    [[nodiscard]] bool setNativeWindowMinimizable(uint64_t Token, bool Minimizable) override {
        return setNativeWindowButtonStyle(Token, Minimizable, EWindowButton::Minimize);
    }

    [[nodiscard]] bool setNativeWindowMaximizable(uint64_t Token, bool Maximizable) override {
        return setNativeWindowButtonStyle(Token, Maximizable, EWindowButton::Maximize);
    }

    [[nodiscard]] bool setNativeWindowClosable(uint64_t Token, bool Closable) override {
        return setNativeWindowButtonStyle(Token, Closable, EWindowButton::Close);
    }

    [[nodiscard]] bool setNativeWindowDecorated(uint64_t Token, bool Decorated) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowBordered(Window, Decorated);
    }

    [[nodiscard]] bool setNativeWindowTransparent(uint64_t Token, bool Transparent) override {
        (void)Token; (void)Transparent;
        // SDL3: SDL_WINDOW_TRANSPARENT 仅创建期标志, 运行时不支持切换;
        // 透明窗口请在 WindowDescriptor.Transparent 创建期声明.
        setBackendError("SDL3: 透明窗口仅创建期可设置(SDL_WINDOW_TRANSPARENT)");
        return false;
    }

    [[nodiscard]] bool setNativeWindowFocusable(uint64_t Token, bool Focusable) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowFocusable(Window, Focusable);
    }

    [[nodiscard]] bool setNativeWindowModal(uint64_t Token, bool Modal) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowModal(Window, Modal);
    }

    // ---- 数据型窗口属性 ----

    [[nodiscard]] bool setNativeWindowOpacity(uint64_t Token, float Opacity) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowOpacity(Window, Opacity);
    }

    [[nodiscard]] bool setNativeWindowAspectRatio(uint64_t Token, float MinAspect,
                                                  float MaxAspect) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowAspectRatio(Window, MinAspect, MaxAspect);
    }

    [[nodiscard]] bool setNativeWindowIcon(uint64_t Token, uint32_t Width, uint32_t Height,
                                           std::span<uint8_t const> Rgba) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        if (Width == 0 || Height == 0 || Rgba.size() < static_cast<size_t>(Width) * Height * 4) {
            setBackendError("图标像素数据长度不足");
            return false;
        }
        SDL_Surface *Surface = SDL_CreateSurface(static_cast<int>(Width),
                                                 static_cast<int>(Height),
                                                 SDL_PIXELFORMAT_RGBA8888);
        if (!Surface) {
            setBackendError(std::string("SDL_CreateSurface 失败: ") + SDL_GetError());
            return false;
        }
        // 按行拷贝(尊重 SDL surface 的 pitch).
        uint8_t const *Src = Rgba.data();
        for (int Row = 0; Row < static_cast<int>(Height); ++Row) {
            std::memcpy(static_cast<uint8_t *>(Surface->pixels) + Row * Surface->pitch,
                        Src + Row * static_cast<size_t>(Width) * 4,
                        static_cast<size_t>(Width) * 4);
        }
        // SDL_SetWindowIcon 内部拷贝(SDL_ConvertSurface), 调用后即可释放.
        bool const Ok = SDL_SetWindowIcon(Window, Surface);
        SDL_DestroySurface(Surface);
        return Ok;
    }

    [[nodiscard]] bool setNativeWindowShape(uint64_t Token, uint32_t Width, uint32_t Height,
                                            std::span<uint8_t const> Alpha) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        if (Width == 0 || Height == 0 || Alpha.size() < static_cast<size_t>(Width) * Height) {
            setBackendError("形状遮罩数据长度不足");
            return false;
        }
        // 形状由 alpha 通道定义(SDL_SetWindowShape 内部拷贝; 需透明窗口).
        SDL_Surface *Surface = SDL_CreateSurface(static_cast<int>(Width),
                                                 static_cast<int>(Height),
                                                 SDL_PIXELFORMAT_ARGB8888);
        if (!Surface) {
            setBackendError(std::string("SDL_CreateSurface 失败: ") + SDL_GetError());
            return false;
        }
        for (uint32_t Y = 0; Y < Height; ++Y) {
            uint8_t *Row = static_cast<uint8_t *>(Surface->pixels) + Y * Surface->pitch;
            for (uint32_t X = 0; X < Width; ++X) {
                uint32_t const A = Alpha[static_cast<size_t>(Y) * Width + X];
                Row[X * 4 + 0] = 0xFF;   // B(内容与形状无关, 仅 alpha 生效)
                Row[X * 4 + 1] = 0xFF;   // G
                Row[X * 4 + 2] = 0xFF;   // R
                Row[X * 4 + 3] = static_cast<uint8_t>(A);
            }
        }
        bool const Ok = SDL_SetWindowShape(Window, Surface);
        SDL_DestroySurface(Surface);
        return Ok;
    }

    [[nodiscard]] bool setNativeWindowTaskbarProgress(uint64_t Token, float Progress) override {
        (void)Token; (void)Progress;
        // 无 SDL 原语: Win32 ITaskbarList3 / macOS dock progress 为平台代码.
        setBackendError("SDL3: 任务栏进度无通用原语(平台代码待补)");
        return false;
    }

    // ---- 输入抓取/光标限制 ----

    [[nodiscard]] bool setNativeWindowMouseGrab(uint64_t Token, bool MouseGrab) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_SetWindowMouseGrab(Window, MouseGrab);
    }

    [[nodiscard]] bool setNativeWindowKeyboardGrab(uint64_t Token, bool KeyboardGrab) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_SetWindowKeyboardGrab(Window, KeyboardGrab);
    }

    [[nodiscard]] bool setNativeWindowRelativeMouseMode(uint64_t Token, bool Enabled) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_SetWindowRelativeMouseMode(Window, Enabled);
    }

    [[nodiscard]] bool setNativeWindowMouseRect(uint64_t Token, Rectangle Rect) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        if (Rect.Width == 0 || Rect.Height == 0) {
            return SDL_SetWindowMouseRect(Window, nullptr);   // 解除限制
        }
        SDL_Rect const SdlRect = toSdlRect(Rect);
        return SDL_SetWindowMouseRect(Window, &SdlRect);
    }

    // ---- 外观/命中测试 ----

    [[nodiscard]] bool setNativeWindowDarkTitlebar(uint64_t Token, bool DarkTitlebar) override {
        (void)Token; (void)DarkTitlebar;
        // 无 SDL 原语: Win32 DWMWA_USE_IMMERSIVE_DARK_MODE / Cocoa NSAppearance.
        setBackendError("SDL3: 深色标题栏无通用原语(平台代码待补)");
        return false;
    }

    [[nodiscard]] bool setNativeWindowHitTest(uint64_t Token,
                                              WindowHitTestArea const& Area) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        HitTestAreas[Token] = Area;
        // 空区域 = 整个窗口 Normal: 卸载回调恢复系统默认.
        if (Area.DragAreas.empty() && Area.ResizeBorder == 0) {
            return SDL_SetWindowHitTest(Window, nullptr, nullptr);
        }
        return SDL_SetWindowHitTest(Window, &SDL3Backend::HitTestCallback, this);
    }

    [[nodiscard]] bool setNativeWindowAlwaysOnTop(uint64_t Token, bool AlwaysOnTop) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        return SDL_SetWindowAlwaysOnTop(Window, AlwaysOnTop);
    }

    [[nodiscard]] bool setNativeWindowFullscreen(uint64_t Token, EFullscreenMode Mode,
                                                 uint64_t MonitorToken) override {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
        auto const Display = static_cast<SDL_DisplayID>(MonitorToken);
        bool Success = true;
        switch (Mode) {
            case EFullscreenMode::Windowed:
                SDL_SetWindowFullscreen(Window, false);
                SDL_SetWindowBordered(Window, true);
                break;
            case EFullscreenMode::Borderless:
                SDL_SetWindowFullscreen(Window, false);
                SDL_SetWindowBordered(Window, false);
                if (Display != 0) {
                    SDL_Rect Bounds;
                    if (SDL_GetDisplayBounds(Display, &Bounds)) {
                        SDL_SetWindowPosition(Window, Bounds.x, Bounds.y);
                        SDL_SetWindowSize(Window, Bounds.w, Bounds.h);
                    }
                }
                break;
            case EFullscreenMode::Exclusive:
                if (Display != 0) {
                    if (SDL_DisplayMode const *ModePtr = SDL_GetCurrentDisplayMode(Display)) {
                        Success = SDL_SetWindowFullscreenMode(Window, ModePtr);
                    } else {
                        Success = false;
                        setBackendError("Exclusive 全屏: 目标显示器无当前显示模式");
                    }
                }
                if (Success) {
                    Success = SDL_SetWindowFullscreen(Window, true);
                }
                SDL_SetWindowBordered(Window, true);
                break;
        }
        return Success;
    }

    [[nodiscard]] bool showNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_ShowWindow(Window);
    }

    [[nodiscard]] bool hideNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_HideWindow(Window);
    }

    [[nodiscard]] bool minimizeNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_MinimizeWindow(Window);
    }

    [[nodiscard]] bool maximizeNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_MaximizeWindow(Window);
    }

    [[nodiscard]] bool restoreNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_RestoreWindow(Window);
    }

    [[nodiscard]] bool raiseNativeWindow(uint64_t Token) override {
        SDL_Window *Window = findWindow(Token);
        return Window && SDL_RaiseWindow(Window);
    }

    [[nodiscard]] WindowState queryNativeWindowState(uint64_t Token) const override {
        SDL_Window const *Window = findWindow(Token);
        if (!Window) {
            return {};
        }
        WindowState State;
        int X = 0, Y = 0, W = 0, H = 0, PixelW = 0, PixelH = 0;
        SDL_GetWindowPosition(const_cast<SDL_Window *>(Window), &X, &Y);
        SDL_GetWindowSize(const_cast<SDL_Window *>(Window), &W, &H);
        SDL_GetWindowSizeInPixels(const_cast<SDL_Window *>(Window), &PixelW, &PixelH);
        State.Bounds      = Rectangle{X, Y, W, H};
        State.PixelWidth  = static_cast<uint32_t>(PixelW > 0 ? PixelW : 0);
        State.PixelHeight = static_cast<uint32_t>(PixelH > 0 ? PixelH : 0);
        State.DpiScale    = SDL_GetWindowDisplayScale(const_cast<SDL_Window *>(Window));
        SDL_WindowFlags const Flags = SDL_GetWindowFlags(const_cast<SDL_Window *>(Window));
        State.Visible    = (Flags & SDL_WINDOW_HIDDEN) == 0;
        State.Focused    = (Flags & SDL_WINDOW_INPUT_FOCUS) != 0;
        State.Minimized  = (Flags & SDL_WINDOW_MINIMIZED) != 0;
        State.Maximized  = (Flags & SDL_WINDOW_MAXIMIZED) != 0;
        State.Fullscreen = (Flags & SDL_WINDOW_FULLSCREEN) != 0;
        return State;
    }

    [[nodiscard]] SafeAreaInsets queryNativeSafeArea(uint64_t Token) const override {
        SDL_Window const *Window = findWindow(Token);
        if (!Window) {
            return {};
        }
        return querySafeAreaOf(const_cast<SDL_Window *>(Window));
    }

    [[nodiscard]] KeyboardInsets queryNativeKeyboardInsets(uint64_t Token) const override {
        (void)Token;
        return {};  // 桌面后端: 无软键盘遮挡
    }

    [[nodiscard]] NativeWindowHandle queryNativeWindowHandle(uint64_t Token) const override {
        SDL_Window const *Window = findWindow(Token);
        if (!Window) {
            return {};
        }
        NativeWindowHandle Result;
        SDL_PropertiesID const Properties = SDL_GetWindowProperties(const_cast<SDL_Window *>(Window));
#if defined(SDL_PLATFORM_WINDOWS)
        Result.Backend = EBackendKind::Win32;
        Result.Handle  = SDL_GetPointerProperty(Properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(SDL_PLATFORM_MACOS)
        // RHI 需要 CAMetalLayer(VK_EXT_metal_surface), 而非 NSWindow:
        // 交出 SDL 管理的 Metal 视图的 backing layer, 生命周期随窗口.
        (void)Properties;
        Result.Backend = EBackendKind::Cocoa;
        auto const ViewIt = MetalViews.find(Token);
        if (ViewIt != MetalViews.end()) {
            Result.Handle = SDL_Metal_GetLayer(ViewIt->second);
        }
#elif defined(SDL_PLATFORM_LINUX)
        if (SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0) {
            Result.Backend = EBackendKind::Wayland;
            Result.Handle  = SDL_GetPointerProperty(Properties, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
        } else {
            Result.Backend = EBackendKind::X11;
            Result.Handle  = reinterpret_cast<void *>(static_cast<uintptr_t>(
                SDL_GetNumberProperty(Properties, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)));
        }
#elif defined(SDL_PLATFORM_ANDROID)
        Result.Backend = EBackendKind::Android;
        Result.Handle  = SDL_GetPointerProperty(Properties, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
#else
        Result.Backend = EBackendKind::SDL3;
        Result.Handle  = const_cast<SDL_Window *>(Window);
#endif
        return Result;
    }

    // ============================ 显示器原语 ===============================

    [[nodiscard]] std::vector<uint64_t> getNativeMonitorTokens() const override {
        std::vector<uint64_t> Tokens;
        int Count = 0;
        SDL_DisplayID *Displays = SDL_GetDisplays(&Count);
        for (int Index = 0; Index < Count; ++Index) {
            Tokens.push_back(static_cast<uint64_t>(Displays[Index]));
        }
        if (Displays) {
            SDL_free(Displays);
        }
        return Tokens;
    }

    [[nodiscard]] uint64_t getNativePrimaryMonitor() const override {
        return static_cast<uint64_t>(SDL_GetPrimaryDisplay());
    }

    [[nodiscard]] uint64_t getNativeMonitorRevision() const noexcept override {
        return MonitorRevision;
    }

    [[nodiscard]] uint64_t getNativeMonitorOfWindow(uint64_t WindowToken) const override {
        SDL_Window const *Window = findWindow(WindowToken);
        if (!Window) {
            return 0;
        }
        return static_cast<uint64_t>(
            SDL_GetDisplayForWindow(const_cast<SDL_Window *>(Window)));
    }

    [[nodiscard]] MonitorProperties queryNativeMonitorProperties(uint64_t MonitorToken) const override {
        auto const Display = static_cast<SDL_DisplayID>(MonitorToken);
        MonitorProperties Props;
        SDL_Rect Rect;
        if (!SDL_GetDisplayBounds(Display, &Rect)) {
            return {};
        }
        Props.Bounds = Rectangle{Rect.x, Rect.y, Rect.w, Rect.h};
        if (SDL_GetDisplayUsableBounds(Display, &Rect)) {
            Props.WorkArea = Rectangle{Rect.x, Rect.y, Rect.w, Rect.h};
        }
        Props.DpiScale = SDL_GetDisplayContentScale(Display);
        if (SDL_DisplayMode const *Mode = SDL_GetCurrentDisplayMode(Display)) {
            Props.RefreshHz = static_cast<uint32_t>(Mode->refresh_rate > 0.0f ? Mode->refresh_rate : 60.0f);
        }
        Props.Hdr     = SDL_GetBooleanProperty(SDL_GetDisplayProperties(Display),
                                               SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN, false);
        Props.Primary = Display == SDL_GetPrimaryDisplay();
        if (char const *Name = SDL_GetDisplayName(Display)) {
            Props.Name = Name;
        }
        return Props;
    }

    [[nodiscard]] std::vector<DisplayMode> queryNativeDisplayModes(uint64_t MonitorToken) const override {
        auto const Display = static_cast<SDL_DisplayID>(MonitorToken);
        std::vector<DisplayMode> Modes;
        int Count = 0;
        SDL_DisplayMode **SdlModes = SDL_GetFullscreenDisplayModes(Display, &Count);
        for (int Index = 0; Index < Count; ++Index) {
            SDL_DisplayMode const *Mode = SdlModes[Index];
            Modes.push_back(DisplayMode{static_cast<uint32_t>(Mode->w),
                                        static_cast<uint32_t>(Mode->h),
                                        static_cast<uint32_t>(Mode->refresh_rate > 0.0f
                                                                  ? Mode->refresh_rate : 60.0f)});
        }
        if (SdlModes) {
            SDL_free(SdlModes);
        }
        return Modes;
    }

    [[nodiscard]] bool setNativeDisplayMode(uint64_t MonitorToken, DisplayMode const& Mode) override {
        // SDL 显示器模式依附于独占全屏窗口, 独立设置无意义: 由 setNativeWindowFullscreen 承担
        (void)MonitorToken; (void)Mode;
        setBackendError("SDL3 后端不支持独立设置显示器模式(需经独占全屏窗口)");
        return false;
    }

    // ============================ 服务原语 =================================

    [[nodiscard]] bool setNativeClipboardText(std::string_view Text) override {
        return SDL_SetClipboardText(std::string(Text).c_str());
    }

    [[nodiscard]] std::string getNativeClipboardText() override {
        char *Text = SDL_GetClipboardText();
        if (!Text) {
            return {};
        }
        std::string Result(Text);
        SDL_free(Text);
        return Result;
    }

    [[nodiscard]] bool hasNativeClipboardText() override {
        return SDL_HasClipboardText();
    }

    [[nodiscard]] bool startNativeTextInput(uint64_t WindowToken, Rectangle CaretRect) override {
        SDL_Window *Window = findWindow(WindowToken);
        if (!Window) {
            return false;
        }
        if (!SDL_StartTextInput(Window)) {
            return false;
        }
        SDL_Rect const Rect = toSdlRect(CaretRect);
        SDL_SetTextInputArea(Window, &Rect, 0);
        return true;
    }

    [[nodiscard]] bool stopNativeTextInput(uint64_t WindowToken) override {
        SDL_Window *Window = findWindow(WindowToken);
        return Window && SDL_StopTextInput(Window);
    }

    [[nodiscard]] bool isNativeTextInputActive(uint64_t WindowToken) const override {
        SDL_Window const *Window = findWindow(WindowToken);
        return Window && SDL_TextInputActive(const_cast<SDL_Window *>(Window));
    }

    [[nodiscard]] bool setNativeCaretRect(uint64_t WindowToken, Rectangle CaretRect) override {
        SDL_Window *Window = findWindow(WindowToken);
        if (!Window) {
            return false;
        }
        SDL_Rect const Rect = toSdlRect(CaretRect);
        SDL_SetTextInputArea(Window, &Rect, 0);
        return true;
    }

    [[nodiscard]] bool showNativeCursor(bool Show) override {
        return Show ? SDL_ShowCursor() : SDL_HideCursor();
    }

    [[nodiscard]] bool isNativeCursorVisible() override {
        return SDL_CursorVisible();
    }

    [[nodiscard]] bool setNativeCursorShape(ECursorShape Shape) override {
        auto const Found = CursorCache.find(Shape);
        SDL_Cursor *Cursor = nullptr;
        if (Found == CursorCache.end()) {
            Cursor = SDL_CreateSystemCursor(toSdlCursor(Shape));
            CursorCache.emplace(Shape, Cursor);
        } else {
            Cursor = Found->second;
        }
        if (!Cursor) {
            setBackendError(std::string("SDL_CreateSystemCursor 失败: ") + SDL_GetError());
            return false;
        }
        return SDL_SetCursor(Cursor);
    }

    [[nodiscard]] bool warpNativePointer(uint64_t WindowToken, int32_t X, int32_t Y) override {
        SDL_Window *Window = findWindow(WindowToken);
        if (!Window) {
            return false;
        }
        SDL_WarpMouseInWindow(Window, static_cast<float>(X), static_cast<float>(Y));
        return true;
    }

    // ---- 字体原语(委托给平台字体提供者) ----

    [[nodiscard]] std::vector<FontDescriptor> enumerateNativeFonts() override {
        return FontProvider->enumerateFonts();
    }

    [[nodiscard]] FontMatchResult matchNativeFont(FontMatchRequest const& Request) override {
        return FontProvider->matchFont(Request);
    }

    [[nodiscard]] std::vector<FontMatchResult> getNativeFontFallbackChain(std::string_view Language) override {
        return FontProvider->fallbackChain(Language);
    }

    [[nodiscard]] uint64_t getNativeFontRevision() const noexcept override {
        return FontProvider->revision();
    }

private:
    // ============================ 事件翻译 =================================

    void translate(SDL_Event const& Event) noexcept {
        switch (Event.type) {
            // ---- 应用级 ----
            case SDL_EVENT_QUIT:
            case SDL_EVENT_TERMINATING:
                postPlain(EEventType::QuitRequested);
                return;
            case SDL_EVENT_LOW_MEMORY:
                postPlain(EEventType::MemoryWarning);
                return;
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
            case SDL_EVENT_DID_ENTER_BACKGROUND:
                postPlain(EEventType::AppInactive);
                return;
            case SDL_EVENT_WILL_ENTER_FOREGROUND:
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                postPlain(EEventType::AppResumed);
                return;

            // ---- 窗口级 ----
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                postWindow(Event.window, EEventType::WindowCloseRequested);
                return;
            case SDL_EVENT_WINDOW_MOVED: {
                PlatformEvent Out;
                if (!beginWindow(Event.window.windowID, EEventType::WindowMoved, Out)) {
                    return;
                }
                Out.Payload = WindowMovePayload{Event.window.data1, Event.window.data2};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_WINDOW_RESIZED: {
                PlatformEvent Out;
                if (!beginWindow(Event.window.windowID, EEventType::WindowResized, Out)) {
                    return;
                }
                Out.Payload = WindowSizePayload{Event.window.data1, Event.window.data2};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
                PlatformEvent Out;
                if (!beginWindow(Event.window.windowID, EEventType::WindowPixelSizeChanged, Out)) {
                    return;
                }
                Out.Payload = WindowSizePayload{Event.window.data1, Event.window.data2};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: {
                PlatformEvent Out;
                if (!beginWindow(Event.window.windowID, EEventType::WindowDpiChanged, Out)) {
                    return;
                }
                float Scale = 1.0f;
                std::memcpy(&Scale, &Event.window.data1, sizeof(Scale));
                Out.Payload = WindowDpiPayload{Scale};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_WINDOW_MINIMIZED:
                postWindow(Event.window, EEventType::WindowMinimized);
                return;
            case SDL_EVENT_WINDOW_MAXIMIZED:
                postWindow(Event.window, EEventType::WindowMaximized);
                return;
            case SDL_EVENT_WINDOW_RESTORED:
                postWindow(Event.window, EEventType::WindowRestored);
                return;
            case SDL_EVENT_WINDOW_SHOWN:
                postWindow(Event.window, EEventType::WindowShown);
                return;
            case SDL_EVENT_WINDOW_HIDDEN:
                postWindow(Event.window, EEventType::WindowHidden);
                return;
            case SDL_EVENT_DROP_BEGIN: {
                PlatformEvent Out;
                if (!beginWindow(Event.drop.windowID, EEventType::DropBegin, Out)) {
                    return;
                }
                Out.Payload = DropPayload{{}, {}, Event.drop.x, Event.drop.y};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_DROP_FILE: {
                PlatformEvent Out;
                if (!beginWindow(Event.drop.windowID, EEventType::DropFile, Out)) {
                    return;
                }
                Out.Payload = DropPayload{{Event.drop.data ? Event.drop.data : ""}, {},
                                          Event.drop.x, Event.drop.y};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_DROP_TEXT: {
                PlatformEvent Out;
                if (!beginWindow(Event.drop.windowID, EEventType::DropText, Out)) {
                    return;
                }
                Out.Payload = DropPayload{{}, Event.drop.data ? Event.drop.data : "",
                                          Event.drop.x, Event.drop.y};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_DROP_COMPLETE: {
                PlatformEvent Out;
                if (!beginWindow(Event.drop.windowID, EEventType::DropEnd, Out)) {
                    return;
                }
                Out.Payload = DropPayload{{}, {}, Event.drop.x, Event.drop.y};
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                postWindow(Event.window, EEventType::WindowFocusGained);
                return;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                postWindow(Event.window, EEventType::WindowFocusLost);
                return;
            case SDL_EVENT_WINDOW_MOUSE_ENTER:
                postWindow(Event.window, EEventType::WindowEntered);
                return;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                postWindow(Event.window, EEventType::WindowLeft);
                return;
            case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED: {
                PlatformEvent Out;
                if (!beginWindow(Event.window.windowID, EEventType::SafeAreaChanged, Out)) {
                    return;
                }
                if (SDL_Window *Window = findWindowBySdlId(Event.window.windowID)) {
                    Out.Payload = SafeAreaPayload{querySafeAreaOf(Window)};
                    postEvent(std::move(Out));
                }
                return;
            }
            case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
                // 跨屏移动: 通常伴随 DISPLAY_SCALE_CHANGED, 此处仅确保 DPI 事实被跟进
                return;

            // ---- 显示器级: 只递增拓扑版本号, 前端对账后发出事件 ----
            case SDL_EVENT_DISPLAY_ADDED:
            case SDL_EVENT_DISPLAY_REMOVED:
            case SDL_EVENT_DISPLAY_ORIENTATION:
            case SDL_EVENT_DISPLAY_MOVED:
            case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
            case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
            case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
                ++MonitorRevision;
                return;

            // ---- 设备级 ----
            case SDL_EVENT_KEYBOARD_ADDED:
                postDevice(static_cast<DeviceId>(Event.kdevice.which), EDeviceClass::Keyboard,
                           SDL_GetKeyboardNameForID(Event.kdevice.which), true);
                return;
            case SDL_EVENT_KEYBOARD_REMOVED:
                postDevice(static_cast<DeviceId>(Event.kdevice.which), EDeviceClass::Keyboard,
                           SDL_GetKeyboardNameForID(Event.kdevice.which), false);
                return;
            case SDL_EVENT_MOUSE_ADDED:
                postDevice(static_cast<DeviceId>(Event.mdevice.which), EDeviceClass::Mouse,
                           SDL_GetMouseNameForID(Event.mdevice.which), true);
                return;
            case SDL_EVENT_MOUSE_REMOVED:
                postDevice(static_cast<DeviceId>(Event.mdevice.which), EDeviceClass::Mouse,
                           SDL_GetMouseNameForID(Event.mdevice.which), false);
                return;
            case SDL_EVENT_GAMEPAD_ADDED:
                postDevice(static_cast<DeviceId>(Event.gdevice.which), EDeviceClass::Gamepad,
                           SDL_GetGamepadNameForID(Event.gdevice.which), true);
                return;
            case SDL_EVENT_GAMEPAD_REMOVED:
                postDevice(static_cast<DeviceId>(Event.gdevice.which), EDeviceClass::Gamepad,
                           SDL_GetGamepadNameForID(Event.gdevice.which), false);
                return;

            // ---- 键盘/文本 ----
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP: {
                PlatformEvent Out;
                if (!beginWindow(Event.key.windowID,
                                 Event.type == SDL_EVENT_KEY_DOWN ? EEventType::KeyDown : EEventType::KeyUp,
                                 Out)) {
                    return;
                }
                KeyPayload Payload;
                Payload.Device    = static_cast<DeviceId>(Event.key.which);
                Payload.ScanCode  = static_cast<uint32_t>(Event.key.scancode);
                Payload.KeyCode   = static_cast<uint32_t>(Event.key.key);
                Payload.Key       = mapSdlKey(Event.key.key);   // 平台无关键位(引擎/游戏消费)
                Payload.Modifiers = static_cast<uint16_t>(Event.key.mod);
                Payload.Repeat    = Event.key.repeat;
                Out.Payload = Payload;
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_TEXT_INPUT: {
                PlatformEvent Out;
                if (!beginWindow(Event.text.windowID, EEventType::TextInput, Out)) {
                    return;
                }
                TextPayload Payload;
                Payload.Text = Event.text.text;
                Out.Payload = std::move(Payload);
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_TEXT_EDITING: {
                PlatformEvent Out;
                if (!beginWindow(Event.edit.windowID, EEventType::TextEditing, Out)) {
                    return;
                }
                TextPayload Payload;
                Payload.Text         = Event.edit.text;
                Payload.CursorStart  = Event.edit.start >= 0 ? Event.edit.start : 0;
                Payload.CursorLength = Event.edit.length >= 0 ? Event.edit.length : 0;
                Out.Payload = std::move(Payload);
                postEvent(std::move(Out));
                return;
            }

            // ---- 鼠标 ----
            case SDL_EVENT_MOUSE_MOTION: {
                PlatformEvent Out;
                if (!beginWindow(Event.motion.windowID, EEventType::PointerMoved, Out)) {
                    return;
                }
                PointerMovePayload Payload;
                Payload.Device    = static_cast<DeviceId>(Event.motion.which);
                Payload.Kind      = EPointerKind::Mouse;
                Payload.X         = Event.motion.x;
                Payload.Y         = Event.motion.y;
                Payload.RelativeX = Event.motion.xrel;
                Payload.RelativeY = Event.motion.yrel;
                Payload.Pressure  = (Event.motion.state & SDL_BUTTON_LMASK) ? 1.0f : 0.0f;
                Out.Payload = Payload;
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                PlatformEvent Out;
                bool const Pressed = Event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (!beginWindow(Event.button.windowID,
                                 Pressed ? EEventType::PointerDown : EEventType::PointerUp, Out)) {
                    return;
                }
                PointerButtonPayload Payload;
                Payload.Device  = static_cast<DeviceId>(Event.button.which);
                Payload.Kind    = EPointerKind::Mouse;
                Payload.X       = Event.button.x;
                Payload.Y       = Event.button.y;
                Payload.Button  = Event.button.button;
                Payload.Clicks  = Event.button.clicks;
                Payload.Pressed = Pressed;
                Out.Payload = Payload;
                postEvent(std::move(Out));
                return;
            }
            case SDL_EVENT_MOUSE_WHEEL: {
                PlatformEvent Out;
                if (!beginWindow(Event.wheel.windowID, EEventType::PointerScroll, Out)) {
                    return;
                }
                PointerScrollPayload Payload;
                Payload.Device = static_cast<DeviceId>(Event.wheel.which);
                Payload.X      = Event.wheel.mouse_x;
                Payload.Y      = Event.wheel.mouse_y;
                Payload.ScrollX = Event.wheel.x;
                Payload.ScrollY = Event.wheel.y;
                if (Event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
                    Payload.ScrollX = -Payload.ScrollX;
                    Payload.ScrollY = -Payload.ScrollY;
                }
                Out.Payload = Payload;
                postEvent(std::move(Out));
                return;
            }

            // ---- 触摸(坐标为归一化 0..1, 换算为窗口逻辑坐标) ----
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: {
                EEventType Type = EEventType::TouchBegan;
                switch (Event.type) {
                    case SDL_EVENT_FINGER_MOTION:  Type = EEventType::TouchMoved;  break;
                    case SDL_EVENT_FINGER_UP:     Type = EEventType::TouchEnded;  break;
                    case SDL_EVENT_FINGER_CANCELED: Type = EEventType::TouchCancelled; break;
                    default: break;
                }
                PlatformEvent Out;
                if (!beginWindow(Event.tfinger.windowID, Type, Out)) {
                    return;
                }
                TouchPayload Payload;
                Payload.Device = static_cast<DeviceId>(Event.tfinger.touchID);
                Payload.TouchId = static_cast<int64_t>(
                    (static_cast<uint64_t>(Event.tfinger.touchID & 0xFFFFFFFFu) << 32) |
                    static_cast<uint64_t>(Event.tfinger.fingerID & 0xFFFFFFFFu));
                Payload.Pressure = Event.tfinger.pressure;
                // 归一化坐标 → 窗口逻辑坐标
                int Width = 0, Height = 0;
                if (SDL_Window *Window = findWindowBySdlId(Event.tfinger.windowID)) {
                    SDL_GetWindowSize(Window, &Width, &Height);
                }
                Payload.X = Event.tfinger.x * static_cast<float>(Width > 0 ? Width : 1);
                Payload.Y = Event.tfinger.y * static_cast<float>(Height > 0 ? Height : 1);
                Out.Payload = Payload;
                postEvent(std::move(Out));
                return;
            }

            default:
                return;
        }
    }

    /// @brief 无负载事件(应用级/窗口级通用).
    void postPlain(EEventType Type) noexcept {
        PlatformEvent Event;
        Event.Type = Type;
        postEvent(std::move(Event));
    }

    /// @brief 窗口级无负载事件(按 SDL_WindowID 解析窗口).
    void postWindow(SDL_WindowEvent const& SdlEvent, EEventType Type) noexcept {
        PlatformEvent Event;
        if (!beginWindow(SdlEvent.windowID, Type, Event)) {
            return;
        }
        postEvent(std::move(Event));
    }

    /// @brief 设备热插拔事件.
    void postDevice(DeviceId Id, EDeviceClass Class, char const* Name, bool Connected) noexcept {
        PlatformEvent Event;
        Event.Type = Connected ? EEventType::DeviceConnected : EEventType::DeviceDisconnected;
        DeviceInfo Info;
        Info.Id    = Id;
        Info.Class = Class;
        if (Name) {
            Info.Name = Name;
        }
        Event.Payload = DevicePayload{std::move(Info)};
        postEvent(std::move(Event));
    }

    /// @brief 解析窗口并初始化事件公共字段; 窗口未知返回 false(事件丢弃).
    [[nodiscard]] bool beginWindow(SDL_WindowID SdlWindowId, EEventType Type,
                                   PlatformEvent& Out) noexcept {
        WindowRef const Ref = resolveWindow(SdlWindowId);
        if (Ref == InvalidWindow) {
            return false;
        }
        Out.Type   = Type;
        Out.Window = Ref;
        return true;
    }

    /// @brief 投递到前端队列.
    void postEvent(PlatformEvent Event) noexcept {
        if (Context.Poster) {
            (void)Context.Poster->post(std::move(Event));
        }
    }

    // ============================ 查询辅助 =================================

    /// @brief EWindowHitZone → SDL_HitTestResult.
    [[nodiscard]] static SDL_HitTestResult toSdlHitZone(EWindowHitZone Zone) noexcept {
        switch (Zone) {
            case EWindowHitZone::Draggable:        return SDL_HITTEST_DRAGGABLE;
            case EWindowHitZone::ResizeTopLeft:    return SDL_HITTEST_RESIZE_TOPLEFT;
            case EWindowHitZone::ResizeTop:        return SDL_HITTEST_RESIZE_TOP;
            case EWindowHitZone::ResizeTopRight:   return SDL_HITTEST_RESIZE_TOPRIGHT;
            case EWindowHitZone::ResizeRight:      return SDL_HITTEST_RESIZE_RIGHT;
            case EWindowHitZone::ResizeBottomRight:return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
            case EWindowHitZone::ResizeBottom:     return SDL_HITTEST_RESIZE_BOTTOM;
            case EWindowHitZone::ResizeBottomLeft: return SDL_HITTEST_RESIZE_BOTTOMLEFT;
            case EWindowHitZone::ResizeLeft:       return SDL_HITTEST_RESIZE_LEFT;
            case EWindowHitZone::Normal:
            default:
                return SDL_HITTEST_NORMAL;
        }
    }

    /// @brief 原生 hit-test 回调(callback_data = SDL3Backend 实例):
    ///        按窗口已注册的命中测试区域返回区域类别.
    static SDL_HitTestResult SDLCALL HitTestCallback(SDL_Window *Win,
                                                     SDL_Point const *Point,
                                                     void *Data) noexcept {
        auto *Self = static_cast<SDL3Backend *>(Data);
        if (!Self || !Win || !Point) {
            return SDL_HITTEST_NORMAL;
        }
        auto const IdIt = Self->WindowIdToToken.find(SDL_GetWindowID(Win));
        if (IdIt == Self->WindowIdToToken.end()) {
            return SDL_HITTEST_NORMAL;
        }
        auto const AreaIt = Self->HitTestAreas.find(IdIt->second);
        if (AreaIt == Self->HitTestAreas.end()) {
            return SDL_HITTEST_NORMAL;
        }
        WindowHitTestArea const& Area = AreaIt->second;
        for (Rectangle const& DragArea : Area.DragAreas) {
            if (DragArea.contains(Point->x, Point->y)) {
                return SDL_HITTEST_DRAGGABLE;
            }
        }
        if (Area.ResizeBorder > 0) {
            int W = 0, H = 0;
            SDL_GetWindowSize(Win, &W, &H);
            int64_t const B = Area.ResizeBorder;
            bool const L = Point->x < B, R = Point->x >= static_cast<int64_t>(W) - B;
            bool const T = Point->y < B, Btm = Point->y >= static_cast<int64_t>(H) - B;
            if (L && T)     return SDL_HITTEST_RESIZE_TOPLEFT;
            if (R && T)     return SDL_HITTEST_RESIZE_TOPRIGHT;
            if (L && Btm)   return SDL_HITTEST_RESIZE_BOTTOMLEFT;
            if (R && Btm)   return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
            if (T)          return SDL_HITTEST_RESIZE_TOP;
            if (Btm)        return SDL_HITTEST_RESIZE_BOTTOM;
            if (L)          return SDL_HITTEST_RESIZE_LEFT;
            if (R)          return SDL_HITTEST_RESIZE_RIGHT;
        }
        return SDL_HITTEST_NORMAL;
    }

    /// @brief 最小化/最大化/关闭按钮的原生开关(视觉; 行为策略在前端).
    /// @note SDL3 无此原语: Windows 走 GWL_STYLE/SC_CLOSE, 其余平台
    ///       返回 false(前端策略仍生效, 见 WindowManagerImpl).
    enum class EWindowButton : uint8_t { Minimize, Maximize, Close };

    [[nodiscard]] bool setNativeWindowButtonStyle(uint64_t Token, bool Enabled,
                                                  EWindowButton Button) noexcept {
        SDL_Window *Window = findWindow(Token);
        if (!Window) {
            return false;
        }
#if defined(SDL_PLATFORM_WINDOWS)
        HWND const Hwnd = static_cast<HWND>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(Window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        if (!Hwnd) {
            setBackendError("窗口原生句柄(HWND)不可用");
            return false;
        }
        if (Button == EWindowButton::Close) {
            HMENU const SystemMenu = GetSystemMenu(Hwnd, FALSE);
            if (!SystemMenu) {
                setBackendError("GetSystemMenu 失败");
                return false;
            }
            EnableMenuItem(SystemMenu, SC_CLOSE,
                           MF_BYCOMMAND | (Enabled ? MF_ENABLED : MF_GRAYED));
            return true;
        }
        LONG_PTR const Bit = (Button == EWindowButton::Minimize) ? WS_MINIMIZEBOX
                                                                 : WS_MAXIMIZEBOX;
        LONG_PTR Style = GetWindowLongPtrW(Hwnd, GWL_STYLE);
        Style = Enabled ? (Style | Bit) : (Style & ~Bit);
        SetWindowLongPtrW(Hwnd, GWL_STYLE, Style);
        // 样式变化后重刷非客户区(SWP_FRAMECHANGED).
        SetWindowPos(Hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                         SWP_FRAMECHANGED);
        return true;
#else
        // macOS(NSWindow styleMask)/X11(_MOTIF_WM_HINTS)需平台原生代码;
        // 前端策略(minimizable=false 拒绝最小化等)在所有平台生效.
        setBackendError("当前平台不支持原生按钮开关(策略已在前端生效)");
        (void)Button;
        return false;
#endif
    }

    [[nodiscard]] SDL_Window *findWindow(uint64_t Token) const noexcept {
        auto const Found = TokenToWindow.find(Token);
        return Found == TokenToWindow.end() ? nullptr : Found->second;
    }

    [[nodiscard]] SDL_Window *findWindowBySdlId(SDL_WindowID Id) const noexcept {
        auto const Found = WindowIdToToken.find(Id);
        return Found == WindowIdToToken.end() ? nullptr : findWindow(Found->second);
    }

    [[nodiscard]] WindowRef resolveWindow(SDL_WindowID Id) const noexcept {
        auto const Found = WindowIdToToken.find(Id);
        if (Found == WindowIdToToken.end() || !Context.WindowResolver) {
            return InvalidWindow;
        }
        return Context.WindowResolver->resolveWindowToken(Found->second);
    }

    /// @brief 安全区矩形 → 窗口本地 insets(桌面端矩形=窗口区域, insets 恒零).
    [[nodiscard]] static SafeAreaInsets querySafeAreaOf(SDL_Window *Window) noexcept {
        SafeAreaInsets Insets;
        SDL_Rect Rect;
        int WindowWidth = 0, WindowHeight = 0;
        if (!SDL_GetWindowSafeArea(Window, &Rect)) {
            return Insets;
        }
        SDL_GetWindowSize(Window, &WindowWidth, &WindowHeight);
        if (WindowWidth <= 0 || WindowHeight <= 0) {
            return Insets;
        }
        Insets.Left   = Rect.x;
        Insets.Top    = Rect.y;
        Insets.Right  = WindowWidth - Rect.x - Rect.w;
        Insets.Bottom = WindowHeight - Rect.y - Rect.h;
        return Insets;
    }

    void setBackendError(std::string Message) noexcept {
        LastError = std::move(Message);
    }

    BackendContext Context;
    AppCapabilities Capabilities;
    std::string     LastError;

    std::unordered_map<uint64_t, SDL_Window *>   TokenToWindow;    // 后端 token → SDL_Window
    std::unordered_map<SDL_WindowID, uint64_t>   WindowIdToToken;  // SDL_WindowID → 后端 token
    std::unordered_map<uint64_t, WindowHitTestArea> HitTestAreas;  // 后端 token → 命中测试区域
    std::map<ECursorShape, SDL_Cursor *>         CursorCache;      // 形状 → 系统光标(缓存)
#if defined(SDL_PLATFORM_MACOS)
    std::unordered_map<uint64_t, SDL_MetalView>  MetalViews;       // 后端 token → Metal 视图
#endif

    std::unique_ptr<IFontProvider> FontProvider;  // 平台字体提供者(CoreText / Null 占位)

    uint64_t MonitorRevision{0};
};

std::unique_ptr<IApplicationBackend> createSdl3Backend() {
    return std::make_unique<SDL3Backend>();
}

} // namespace infra::platform
