#pragma once

#include <infra/platform/IGenericApplication.hpp>

#include <functional>
#include <memory>

namespace infra::platform {
class ApplicationImpl;
}

namespace infra {

/**
 * @brief 平台抽象门面(具体实现): 初始化/关闭 + 五子模块访问.
 * @note 不可拷贝; 析构自动 shutdown. 实例通常由应用栈上持有(单实例).
 */
class GenericApplication final : public IGenericApplication {
public:
    GenericApplication() noexcept;
    ~GenericApplication() override;

    GenericApplication(GenericApplication const&) = delete;
    GenericApplication& operator=(GenericApplication const&) = delete;

    [[nodiscard]] bool initialize(AppInitDescriptor Desc) override;
    void               shutdown() noexcept override;
    [[nodiscard]] bool isInitialized() const noexcept override;
    [[nodiscard]] EAppLifecycle getLifecycle() const noexcept override;
    [[nodiscard]] AppCapabilities const& getCapabilities() const noexcept override;

    [[nodiscard]] IWindowManager& getWindowManager() noexcept override;
    [[nodiscard]] IMonitorManager& getMonitorManager() noexcept override;
    [[nodiscard]] IEventSource& getEventSource() noexcept override;
    [[nodiscard]] ISurfaceManager& getSurfaceManager() noexcept override;
    [[nodiscard]] IServices& getServices() noexcept override;
    [[nodiscard]] IFontManager& getFontManager() noexcept override;
    [[nodiscard]] PlatformEventBus* getEventBus() noexcept override;
    [[nodiscard]] IApplicationBackend *getBackend() noexcept override;

    void postDeferred(std::function<void()> Task) noexcept override;
    void executeDeferred() noexcept override;

    [[nodiscard]] PlatformError const& lastError() const noexcept override;

private:
    void ensureImpl() noexcept;

    std::unique_ptr<platform::ApplicationImpl> Impl;
};

} // namespace infra
