// WindowManagerImpl.cpp — 窗口管理器前端实现: 句柄表 + 后端转发 + 生命周期事件.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

namespace {

/// @brief 校验创建参数; 合法返回 true.
[[nodiscard]] bool validateDescriptor(WindowDescriptor const& Desc) noexcept {
    if (Desc.Bounds.Width <= 0 || Desc.Bounds.Height <= 0) {
        return false;
    }
    if (Desc.MinWidth != 0 && Desc.MaxWidth != 0 && Desc.MinWidth > Desc.MaxWidth) {
        return false;
    }
    if (Desc.MinHeight != 0 && Desc.MaxHeight != 0 && Desc.MinHeight > Desc.MaxHeight) {
        return false;
    }
    return true;
}

} // namespace

WindowManagerImpl::WindowManagerImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

WindowRef WindowManagerImpl::createWindow(WindowDescriptor const& Desc) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "createWindow: 平台未初始化");
        return InvalidWindow;
    }
    if (!validateDescriptor(Desc)) {
        setError(EStatus::InvalidArgument, "createWindow: 尺寸须为正, 且 Min <= Max");
        return InvalidWindow;
    }

    IApplicationBackend *Backend = Owner.backend();
    uint64_t const Token = Owner.allocateWindowToken();
    if (!Backend->createNativeWindow(Token, Desc)) {
        PlatformError Error;
        Error.Code    = EStatus::Error;
        Error.Message = "createWindow: 后端创建窗口失败: ";
        Error.Message += Backend->getBackendError();
        LastError = Error;
        return InvalidWindow;
    }

    WindowRef const Ref = Windows.insert(Token);
    if (Ref == InvalidWindow) {
        // 句柄表容量耗尽: 回滚刚创建的原生窗口
        Backend->destroyNativeWindow(Token);
        setError(EStatus::Error, "createWindow: 窗口句柄表容量耗尽");
        return InvalidWindow;
    }
    TokenToRef.emplace(Token, Ref);

    PlatformEvent Event;
    Event.Type   = EEventType::WindowCreated;
    Event.Window = Ref;
    (void)Owner.post(std::move(Event));
    return Ref;
}

bool WindowManagerImpl::destroyWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }

    Owner.backend()->destroyNativeWindow(Token);
    Windows.erase(Window);
    TokenToRef.erase(Token);

    PlatformEvent Event;
    Event.Type   = EEventType::WindowDestroyed;
    Event.Window = Window;
    (void)Owner.post(std::move(Event));
    return true;
}

bool WindowManagerImpl::isWindowValid(WindowRef Window) const noexcept {
    return Windows.isValid(Window);
}

bool WindowManagerImpl::setTitle(WindowRef Window, std::string_view Title) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowTitle(Token, Title);
}

bool WindowManagerImpl::setBounds(WindowRef Window, Rectangle Bounds) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowBounds(Token, Bounds);
}

bool WindowManagerImpl::setMinimumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowMinimumSize(Token, Width, Height);
}

bool WindowManagerImpl::setMaximumSize(WindowRef Window, uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowMaximumSize(Token, Width, Height);
}

bool WindowManagerImpl::setResizable(WindowRef Window, bool Resizable) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowResizable(Token, Resizable);
}

bool WindowManagerImpl::setAlwaysOnTop(WindowRef Window, bool AlwaysOnTop) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeWindowAlwaysOnTop(Token, AlwaysOnTop);
}

bool WindowManagerImpl::setFullscreen(WindowRef Window, EFullscreenMode Mode, MonitorRef Target) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    uint64_t MonitorToken = 0;
    if (Target != InvalidMonitor) {
        MonitorToken = Owner.monitorManager().resolveToken(Target);
        if (MonitorToken == 0) {
            setError(EStatus::InvalidHandle, "setFullscreen: 目标显示器句柄无效");
            return false;
        }
    }
    return Owner.backend()->setNativeWindowFullscreen(Token, Mode, MonitorToken);
}

bool WindowManagerImpl::showWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->showNativeWindow(Token);
}

bool WindowManagerImpl::hideWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->hideNativeWindow(Token);
}

bool WindowManagerImpl::minimizeWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->minimizeNativeWindow(Token);
}

bool WindowManagerImpl::maximizeWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->maximizeNativeWindow(Token);
}

bool WindowManagerImpl::restoreWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->restoreNativeWindow(Token);
}

bool WindowManagerImpl::raiseWindow(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->raiseNativeWindow(Token);
}

WindowState WindowManagerImpl::getState(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeWindowState(Token);
}

bool WindowManagerImpl::isFocused(WindowRef Window) const noexcept {
    return getState(Window).Focused;
}

WindowRef WindowManagerImpl::getFocusedWindow() const noexcept {
    for (auto const& [Token, Ref] : TokenToRef) {
        (void)Token;
        if (Windows.isValid(Ref) &&
            Owner.backend()->queryNativeWindowState(Token).Focused) {
            return Ref;
        }
    }
    return InvalidWindow;
}

SafeAreaInsets WindowManagerImpl::getSafeArea(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeSafeArea(Token);
}

KeyboardInsets WindowManagerImpl::getKeyboardInsets(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeKeyboardInsets(Token);
}

NativeWindowHandle WindowManagerImpl::getNativeHandle(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Window);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeWindowHandle(Token);
}

PlatformError const& WindowManagerImpl::lastError() const noexcept {
    return LastError;
}

WindowRef WindowManagerImpl::findRefByToken(uint64_t Token) const noexcept {
    auto const Found = TokenToRef.find(Token);
    if (Found == TokenToRef.end()) {
        return InvalidWindow;
    }
    return Found->second;
}

uint64_t WindowManagerImpl::findTokenByRef(WindowRef Window) const noexcept {
    uint64_t const *Token = Windows.get(Window);
    return Token ? *Token : 0;
}

void WindowManagerImpl::destroyAllForShutdown() noexcept {
    for (auto const& [Token, Ref] : TokenToRef) {
        (void)Ref;
        Owner.backend()->destroyNativeWindow(Token);
    }
    // 清空注册表(不再逐句柄 erase: 关闭阶段无人再持句柄)
    TokenToRef.clear();
    Windows = HandleTable<uint64_t>{};
}

uint64_t WindowManagerImpl::resolveToken(WindowRef Window) const noexcept {
    uint64_t const *Token = Windows.get(Window);
    if (!Token) {
        setError(EStatus::InvalidHandle, "窗口句柄无效(已销毁或从未存在)");
        return 0;
    }
    return *Token;
}

void WindowManagerImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
