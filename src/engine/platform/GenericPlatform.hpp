// GenericPlatform.hpp — SDL3-backed concrete platform implementation.

#pragma once

#include <engine/platform/IGenericPlatform.h>

namespace pictor::platform {

class GenericPlatform final : public IGenericPlatform {
public:
    GenericPlatform() = default;
    ~GenericPlatform() override;

    GenericPlatform(const GenericPlatform &) = delete;
    GenericPlatform &operator=(const GenericPlatform &) = delete;

    [[nodiscard]] bool init() override;
    void               shutdown() noexcept override;
    [[nodiscard]] std::unique_ptr<IGenericWindow> createWindow(const WindowDescriptor &Desc) override;

private:
    bool Initialized = false;
};

} // namespace pictor::platform
