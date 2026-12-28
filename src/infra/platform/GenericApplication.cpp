// GenericApplication.cpp — 平台抽象门面实现(前端): pimpl 委托到 ApplicationImpl.

#include <infra/platform/GenericApplication.hpp>

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra {

// 特殊成员函数全部在 .cpp 中定义: ApplicationImpl 为不完整类型(pimpl),
// 在类内默认生成会于头文件处实例化 default_delete<ApplicationImpl> 而失败.
GenericApplication::GenericApplication() noexcept = default;

GenericApplication::~GenericApplication() {
    shutdown();
}

bool GenericApplication::initialize(AppInitDescriptor Desc) {
    if (Impl && Impl->isInitialized()) {
        return true;
    }
    // 未初始化: 新参数携带后端(或首次调用)时重建实现; 否则沿用旧实现重试
    if (!Impl || Desc.Backend) {
        Impl = std::make_unique<platform::ApplicationImpl>(std::move(Desc));
    }
    return Impl->init();
}

void GenericApplication::shutdown() noexcept {
    if (Impl) {
        Impl->shutdown();
    }
}

bool GenericApplication::isInitialized() const noexcept {
    return Impl && Impl->isInitialized();
}

EAppLifecycle GenericApplication::getLifecycle() const noexcept {
    return Impl ? Impl->getLifecycle() : EAppLifecycle::Inactive;
}

AppCapabilities const& GenericApplication::getCapabilities() const noexcept {
    static const AppCapabilities EmptyCapabilities;
    return Impl ? Impl->getCapabilities() : EmptyCapabilities;
}

IWindowManager& GenericApplication::getWindowManager() noexcept {
    ensureImpl();
    return Impl->windowManager();
}

IMonitorManager& GenericApplication::getMonitorManager() noexcept {
    ensureImpl();
    return Impl->monitorManager();
}

IEventSource& GenericApplication::getEventSource() noexcept {
    ensureImpl();
    return Impl->eventSource();
}

ISurfaceManager& GenericApplication::getSurfaceManager() noexcept {
    ensureImpl();
    return Impl->surfaceManager();
}

IServices& GenericApplication::getServices() noexcept {
    ensureImpl();
    return Impl->services();
}

IFontManager& GenericApplication::getFontManager() noexcept {
    ensureImpl();
    return Impl->fontManager();
}

PlatformEventBus* GenericApplication::getEventBus() noexcept {
    // 未初始化返回 nullptr(区别于子模块的惰性空实现: 总线接线依赖后端
    // 就绪, 无"空总线"语义).
    return Impl ? Impl->eventBus() : nullptr;
}

void GenericApplication::ensureImpl() noexcept {
    // 未初始化时惰性创建空实现: 管理器可用但全部操作返回 NotInitialized,
    // 避免"未初始化访问"退化为空指针解引用(错误码语义贯穿始终).
    if (!Impl) {
        Impl = std::make_unique<platform::ApplicationImpl>(AppInitDescriptor{});
    }
}

IApplicationBackend *GenericApplication::getBackend() noexcept {
    return Impl ? Impl->backend() : nullptr;
}

void GenericApplication::postDeferred(std::function<void()> Task) noexcept {
    ensureImpl();
    Impl->postDeferred(std::move(Task));
}

void GenericApplication::executeDeferred() noexcept {
    ensureImpl();
    Impl->executeDeferred();
}

PlatformError const& GenericApplication::lastError() const noexcept {
    static const PlatformError NoError;
    return Impl ? Impl->lastError() : NoError;
}

} // namespace infra
