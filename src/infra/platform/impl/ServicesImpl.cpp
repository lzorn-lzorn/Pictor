// ServicesImpl.cpp — 窗口系统服务前端实现: 后端薄转发 + 错误映射.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

ServicesImpl::ServicesImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

bool ServicesImpl::setClipboardText(std::string_view Text) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "setClipboardText: 平台未初始化");
        return false;
    }
    return Owner.backend()->setNativeClipboardText(Text);
}

std::string ServicesImpl::getClipboardText() noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "getClipboardText: 平台未初始化");
        return {};
    }
    return Owner.backend()->getNativeClipboardText();
}

bool ServicesImpl::hasClipboardText() noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "hasClipboardText: 平台未初始化");
        return false;
    }
    return Owner.backend()->hasNativeClipboardText();
}

bool ServicesImpl::startTextInput(WindowRef Window, Rectangle CaretRect) noexcept {
    LastError = {};
    uint64_t const Token = resolveWindow(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->startNativeTextInput(Token, CaretRect);
}

bool ServicesImpl::stopTextInput(WindowRef Window) noexcept {
    LastError = {};
    uint64_t const Token = resolveWindow(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->stopNativeTextInput(Token);
}

bool ServicesImpl::isTextInputActive(WindowRef Window) const noexcept {
    LastError = {};
    uint64_t const Token = resolveWindow(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->isNativeTextInputActive(Token);
}

bool ServicesImpl::setCaretRect(WindowRef Window, Rectangle CaretRect) noexcept {
    LastError = {};
    uint64_t const Token = resolveWindow(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeCaretRect(Token, CaretRect);
}

bool ServicesImpl::showCursor(bool Show) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "showCursor: 平台未初始化");
        return false;
    }
    return Owner.backend()->showNativeCursor(Show);
}

bool ServicesImpl::isCursorVisible() noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "isCursorVisible: 平台未初始化");
        return false;
    }
    return Owner.backend()->isNativeCursorVisible();
}

bool ServicesImpl::setCursorShape(ECursorShape Shape) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "setCursorShape: 平台未初始化");
        return false;
    }
    return Owner.backend()->setNativeCursorShape(Shape);
}

bool ServicesImpl::warpPointer(WindowRef Window, int32_t X, int32_t Y) noexcept {
    LastError = {};
    uint64_t const Token = resolveWindow(Window);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->warpNativePointer(Token, X, Y);
}

PlatformError const& ServicesImpl::lastError() const noexcept {
    return LastError;
}

uint64_t ServicesImpl::resolveWindow(WindowRef Window) const noexcept {
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "窗口系统服务: 平台未初始化");
        return 0;
    }
    uint64_t const Token = Owner.windowManager().findTokenByRef(Window);
    if (Token == 0) {
        setError(EStatus::InvalidHandle, "窗口系统服务: 窗口句柄无效");
        return 0;
    }
    return Token;
}

void ServicesImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
