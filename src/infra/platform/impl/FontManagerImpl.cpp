// FontManagerImpl.cpp — 系统字体管理器前端实现: 后端转发 + 变更对账.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

FontManagerImpl::FontManagerImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

std::vector<FontDescriptor> FontManagerImpl::enumerateSystemFonts() noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "enumerateSystemFonts: 平台未初始化");
        return {};
    }
    return Owner.backend()->enumerateNativeFonts();
}

FontMatchResult FontManagerImpl::matchFont(FontMatchRequest const& Request) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "matchFont: 平台未初始化");
        return {};
    }
    return Owner.backend()->matchNativeFont(Request);
}

std::vector<FontMatchResult> FontManagerImpl::fallbackChain(std::string_view Language) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "fallbackChain: 平台未初始化");
        return {};
    }
    return Owner.backend()->getNativeFontFallbackChain(Language);
}

PlatformError const& FontManagerImpl::lastError() const noexcept {
    return LastError;
}

void FontManagerImpl::reconcile() noexcept {
    if (!Owner.isBackendActive()) {
        return;
    }
    uint64_t const Revision = Owner.backend()->getNativeFontRevision();
    if (LastRevision != UINT64_MAX && Revision == LastRevision) {
        return;
    }
    bool const HasBaseline = LastRevision != UINT64_MAX;
    LastRevision = Revision;
    if (!HasBaseline) {
        return;  // 首次调用: 仅记录基线, 不产生事件
    }
    // 字体库变更: 只发事件, 引擎侧自行决定重新枚举/重匹配(冷路径)
    PlatformEvent Event;
    Event.Type = EEventType::FontDatabaseChanged;
    (void)Owner.post(std::move(Event));
}

void FontManagerImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
