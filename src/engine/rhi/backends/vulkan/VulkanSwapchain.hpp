// VulkanSwapchain.hpp — 交换链: 代际校验 / 状态机 / surface 恢复 / HDR.

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "Rhi.hpp"
#include "VulkanContext.hpp"

namespace pictor::rhi {

class VulkanDevice;

class VulkanSwapchain final : public RSwapchain {
public:
    VulkanSwapchain(VulkanDevice *Device, const SwapchainDescriptor &Desc);
    ~VulkanSwapchain() override;

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const SwapchainDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] EFormat getFormat() const noexcept override { return Format; }
    [[nodiscard]] EColorSpace getColorSpace() const noexcept override { return ColorSpace; }
    [[nodiscard]] uint32_t getImageCount() const noexcept override { return static_cast<uint32_t>(Images.size()); }
    [[nodiscard]] uint64_t getGeneration() const noexcept override { return Generation; }
    [[nodiscard]] const std::shared_ptr<RImage> &getImage(uint32_t Index) const override;
    [[nodiscard]] const std::shared_ptr<RImageView> &getImageView(uint32_t Index) const override;
    [[nodiscard]] AcquireResult acquireNextImage(const std::shared_ptr<RSemaphore> &SignalSemaphore,
                                                 const std::shared_ptr<RFence> &SignalFence = {},
                                                 uint64_t TimeoutNanoseconds = InfiniteTimeout) override;
    void recreate(uint32_t Width, uint32_t Height) override;
    [[nodiscard]] ESwapchainStatus getStatus() const noexcept override;
    [[nodiscard]] bool recoverSurface(uint32_t Width, uint32_t Height) override;
    [[nodiscard]] bool setHDRMetadata(const HDRMetadata &Metadata) override;
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }

    // 内部(队列 present 回写状态)
    void recordStatus(ESwapchainStatus NewStatus) noexcept;
    [[nodiscard]] vk::SwapchainKHR vkSwapchain() const noexcept { return *Handle; }

private:
    void create(vk::SwapchainKHR OldSwapchain);
    void releaseImages();
    [[nodiscard]] bool retirePresentGeneration() noexcept;   // 仅等呈现队列(窄同步)
    [[nodiscard]] bool isSurfaceExtentChanged() const noexcept;

    VulkanDevice *Device = nullptr;
    VulkanContextPtr Context;
    SwapchainDescriptor Desc;
    EFormat Format{EFormat::Undefined};
    EColorSpace ColorSpace{EColorSpace::SRGB_Nonlinear};
    vk::PresentModeKHR PresentMode{vk::PresentModeKHR::eFifo};
    std::shared_ptr<VulkanSurfaceState> Surface;
    mutable std::atomic<ESwapchainStatus> Status{ESwapchainStatus::OutOfDate};
    vk::raii::SwapchainKHR Handle{nullptr};
    std::vector<std::shared_ptr<RImage>> Images;
    std::vector<std::shared_ptr<RImageView>> Views;
    uint64_t Generation = 0;
    void *NativeHandle = nullptr;
};

} // namespace pictor::rhi
