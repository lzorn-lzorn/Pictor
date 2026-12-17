// SurfaceManagerImpl.cpp — 呈现面管理器前端实现: 交换链生命周期登记 + RHI 转发.

#include <infra/platform/impl/ApplicationImpl.hpp>

namespace infra::platform {

SurfaceManagerImpl::SurfaceManagerImpl(ApplicationImpl &Owner) noexcept
    : Owner(Owner) {
}

void SurfaceManagerImpl::setSurfaceProvider(ISurfaceProvider *Provider) noexcept {
    this->Provider = Provider;
}

SurfaceRef SurfaceManagerImpl::createSurface(SurfaceDescriptor const& Desc) noexcept {
    LastError = {};
    if (!Owner.isBackendActive()) {
        setError(EStatus::NotInitialized, "createSurface: 平台未初始化");
        return InvalidSurface;
    }
    if (!Provider) {
        setError(EStatus::Error, "createSurface: 未注册 ISurfaceProvider");
        return InvalidSurface;
    }
    if (!Owner.windowManager().isWindowValid(Desc.Window)) {
        setError(EStatus::InvalidHandle, "createSurface: 窗口句柄无效");
        return InvalidSurface;
    }

    // 尺寸为 0 时跟随窗口当前像素尺寸
    SurfaceDescriptor Resolved = Desc;
    if (Resolved.Width == 0 || Resolved.Height == 0) {
        WindowState const State = Owner.windowManager().getState(Resolved.Window);
        Resolved.Width  = State.PixelWidth;
        Resolved.Height = State.PixelHeight;
    }
    if (Resolved.Width == 0 || Resolved.Height == 0) {
        setError(EStatus::Error, "createSurface: 窗口像素尺寸不可用(窗口未显示?)");
        return InvalidSurface;
    }

    NativeWindowHandle const Handle = Owner.windowManager().getNativeHandle(Resolved.Window);
    void *const Swapchain = Provider->createSwapchain(Handle, Resolved);
    if (!Swapchain) {
        setError(EStatus::Error, "createSurface: ISurfaceProvider 创建交换链失败");
        return InvalidSurface;
    }

    SurfaceSlot Slot;
    Slot.Swapchain = Swapchain;
    Slot.Info.Window  = Resolved.Window;
    Slot.Info.Present = Resolved.Present;
    Slot.Info.Width   = Resolved.Width;
    Slot.Info.Height  = Resolved.Height;
    return Surfaces.insert(std::move(Slot));
}

bool SurfaceManagerImpl::destroySurface(SurfaceRef Surface) noexcept {
    LastError = {};
    SurfaceSlot *Slot = Surfaces.get(Surface);
    if (!Slot) {
        setError(EStatus::InvalidHandle, "destroySurface: 呈现面句柄无效");
        return false;
    }
    if (!Provider) {
        setError(EStatus::Error, "destroySurface: 未注册 ISurfaceProvider");
        return false;
    }
    Provider->destroySwapchain(Slot->Swapchain);
    Surfaces.erase(Surface);
    return true;
}

bool SurfaceManagerImpl::resizeSurface(SurfaceRef Surface, uint32_t Width, uint32_t Height) noexcept {
    LastError = {};
    SurfaceSlot *Slot = Surfaces.get(Surface);
    if (!Slot) {
        setError(EStatus::InvalidHandle, "resizeSurface: 呈现面句柄无效");
        return false;
    }
    if (Width == 0 || Height == 0) {
        setError(EStatus::InvalidArgument, "resizeSurface: 尺寸须为正");
        return false;
    }
    if (!Provider) {
        setError(EStatus::Error, "resizeSurface: 未注册 ISurfaceProvider");
        return false;
    }
    Provider->resizeSwapchain(Slot->Swapchain, Width, Height);
    Slot->Info.Width  = Width;
    Slot->Info.Height = Height;
    return true;
}

bool SurfaceManagerImpl::presentSurface(SurfaceRef Surface) noexcept {
    LastError = {};
    SurfaceSlot *Slot = Surfaces.get(Surface);
    if (!Slot) {
        setError(EStatus::InvalidHandle, "presentSurface: 呈现面句柄无效");
        return false;
    }
    if (!Provider) {
        setError(EStatus::Error, "presentSurface: 未注册 ISurfaceProvider");
        return false;
    }
    return Provider->presentSwapchain(Slot->Swapchain);
}

bool SurfaceManagerImpl::setPresentMode(SurfaceRef Surface, EPresentMode Present) noexcept {
    LastError = {};
    SurfaceSlot *Slot = Surfaces.get(Surface);
    if (!Slot) {
        setError(EStatus::InvalidHandle, "setPresentMode: 呈现面句柄无效");
        return false;
    }
    // 呈现模式生效于下一次交换链重建: 仅更新登记信息
    Slot->Info.Present = Present;
    return true;
}

SurfaceInfo SurfaceManagerImpl::getSurfaceInfo(SurfaceRef Surface) const noexcept {
    LastError = {};
    SurfaceSlot const *Slot = Surfaces.get(Surface);
    if (!Slot) {
        setError(EStatus::InvalidHandle, "getSurfaceInfo: 呈现面句柄无效");
        return {};
    }
    return Slot->Info;
}

PlatformError const& SurfaceManagerImpl::lastError() const noexcept {
    return LastError;
}

void SurfaceManagerImpl::destroyAllForShutdown() noexcept {
    if (!Provider) {
        Surfaces.clear();
        return;
    }
    Surfaces.forEachValid([this](uint32_t Handle, SurfaceSlot &Slot) {
        Provider->destroySwapchain(Slot.Swapchain);
        Slot.Swapchain = nullptr;
        (void)Handle;
    });
    Surfaces.clear();
}

void SurfaceManagerImpl::setError(EStatus Code, std::string Message) const noexcept {
    LastError.Code    = Code;
    LastError.Message = std::move(Message);
}

} // namespace infra::platform
