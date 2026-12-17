// MonitorManagerImpl.cpp — 显示器管理器前端实现: 句柄表 + 热插拔对账.
//
// 对账模型: 后端只维护"拓扑版本号"(getNativeMonitorRevision, 显示器增删/
// 模式变化时递增)与稳定 token 列表; 前端在每次 pump 后比对版本号, 自行
// 处理增删改并发出事件 —— 对账逻辑平台无关, Mock 后端可完整测试.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

MonitorManagerImpl::MonitorManagerImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

uint32_t MonitorManagerImpl::getCount() const noexcept {
    return static_cast<uint32_t>(TokenToRef.size());
}

MonitorRef MonitorManagerImpl::getPrimaryMonitor() const noexcept {
    uint64_t const Token = Owner.backend()->getNativePrimaryMonitor();
    if (Token == 0) {
        return InvalidMonitor;
    }
    auto const Found = TokenToRef.find(Token);
    return Found == TokenToRef.end() ? InvalidMonitor : Found->second;
}

MonitorRef MonitorManagerImpl::getMonitorOfWindow(WindowRef Window) const noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "getMonitorOfWindow: 平台未初始化");
        return InvalidMonitor;
    }
    uint64_t const WindowToken = Owner.windowManager().findTokenByRef(Window);
    if (WindowToken == 0) {
        setError(EStatus::InvalidHandle, "getMonitorOfWindow: 窗口句柄无效");
        return InvalidMonitor;
    }
    uint64_t const MonitorToken = Owner.backend()->getNativeMonitorOfWindow(WindowToken);
    if (MonitorToken == 0) {
        return InvalidMonitor;
    }
    auto const Found = TokenToRef.find(MonitorToken);
    return Found == TokenToRef.end() ? InvalidMonitor : Found->second;
}

bool MonitorManagerImpl::isMonitorValid(MonitorRef Monitor) const noexcept {
    return Monitors.isValid(Monitor);
}

MonitorProperties MonitorManagerImpl::getProperties(MonitorRef Monitor) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Monitor);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeMonitorProperties(Token);
}

std::vector<DisplayMode> MonitorManagerImpl::getDisplayModes(MonitorRef Monitor) const noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Monitor);
    if (Token == 0) {
        return {};
    }
    return Owner.backend()->queryNativeDisplayModes(Token);
}

bool MonitorManagerImpl::setDisplayMode(MonitorRef Monitor, DisplayMode const& Mode) noexcept {
    LastError = {};
    uint64_t const Token = resolveToken(Monitor);
    if (Token == 0) {
        return false;
    }
    return Owner.backend()->setNativeDisplayMode(Token, Mode);
}

PlatformError const& MonitorManagerImpl::lastError() const noexcept {
    return LastError;
}

void MonitorManagerImpl::reconcile(bool Force) noexcept {
    if (!Owner.isBackendActive()) {
        return;
    }
    IApplicationBackend *Backend = Owner.backend();

    uint64_t const Revision = Backend->getNativeMonitorRevision();
    if (!Force && Revision == LastRevision) {
        return;
    }
    LastRevision = Revision;

    std::vector<uint64_t> const Tokens = Backend->getNativeMonitorTokens();
    std::unordered_set<uint64_t> Current(Tokens.begin(), Tokens.end());

    // 1) 移除: token 消失 → MonitorDisconnected, 句柄失效
    for (auto It = TokenToRef.begin(); It != TokenToRef.end();) {
        if (!Current.contains(It->first)) {
            MonitorRef const Ref = It->second;
            Monitors.erase(Ref);
            LastProperties.erase(It->first);
            It = TokenToRef.erase(It);

            PlatformEvent Event;
            Event.Type    = EEventType::MonitorDisconnected;
            Event.Payload = MonitorPayload{Ref};
            (void)Owner.post(std::move(Event));
        } else {
            ++It;
        }
    }

    // 2) 新增/变更: 新 token → MonitorConnected; 属性变化 → MonitorPropertiesChanged
    for (uint64_t const Token : Tokens) {
        MonitorProperties const Props = Backend->queryNativeMonitorProperties(Token);
        auto const Found = TokenToRef.find(Token);
        if (Found == TokenToRef.end()) {
            MonitorRef const Ref = Monitors.insert(Token);
            TokenToRef.emplace(Token, Ref);
            LastProperties.emplace(Token, Props);

            PlatformEvent Event;
            Event.Type    = EEventType::MonitorConnected;
            Event.Payload = MonitorPayload{Ref};
            (void)Owner.post(std::move(Event));
        } else {
            auto const SnapshotIt = LastProperties.find(Token);
            if (SnapshotIt == LastProperties.end() || !(SnapshotIt->second == Props)) {
                LastProperties[Token] = Props;

                PlatformEvent Event;
                Event.Type    = EEventType::MonitorPropertiesChanged;
                Event.Payload = MonitorPayload{Found->second};
                (void)Owner.post(std::move(Event));
            }
        }
    }
}

uint64_t MonitorManagerImpl::resolveToken(MonitorRef Monitor) const noexcept {
    uint64_t const *Token = Monitors.get(Monitor);
    if (!Token) {
        setError(EStatus::InvalidHandle, "显示器句柄无效(已移除或从未存在)");
        return 0;
    }
    return *Token;
}

void MonitorManagerImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
