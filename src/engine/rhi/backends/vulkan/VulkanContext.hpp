// VulkanContext.hpp — Vulkan 后端共享所有权根.
//
// Instance / PhysicalDevice / Device / Surface 集中于一个 shared_ptr 上下文,
// 保证所有子对象销毁前这些根对象始终存活; 同时承载队列族索引、设备状态与
// 特性协商结果(VulkanFeatureSet)。所有后端对象持 VulkanContextPtr。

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

#include "Rhi.hpp"
#include "VulkanFeatures.hpp"

namespace pictor::rhi {

// 表面状态 + 代际: surface 重建时替换指针并递增代际, 旧交换链持有旧状态,
// 通过指针比较即可发现 surface 已换代(SurfaceLost)。
struct VulkanSurfaceState final {
    vk::raii::Instance *Instance = nullptr;   // 生命周期由 VulkanContext::Instance 保证
    vk::raii::SurfaceKHR Handle{nullptr};
    uint64_t Generation = 0;
};

struct VulkanContext final {
    ~VulkanContext();

    [[nodiscard]] bool isDeviceLost() const noexcept {
        return DeviceStatus.load(std::memory_order_relaxed) != EDeviceStatus::Ready;
    }

    void markDeviceLost() noexcept {
        DeviceStatus.store(EDeviceStatus::Lost, std::memory_order_relaxed);
    }

    [[nodiscard]] uint32_t familyIndex(ECommandQueueType Type) const noexcept {
        switch (Type) {
            case ECommandQueueType::Compute:  return ComputeQueueFamilyIndex;
            case ECommandQueueType::Copy:     return CopyQueueFamilyIndex;
            case ECommandQueueType::Graphics: return GraphicsQueueFamilyIndex;
        }
        return GraphicsQueueFamilyIndex;
    }

    // 声明顺序 = 析构逆序: Instance 最先声明 → 最后析构(其子对象必须先销毁).
    vk::raii::Instance                  Instance{nullptr};
    std::vector<vk::raii::PhysicalDevice> PhysicalDevices;   // 与 RHI 的适配器表一一对应
    vk::raii::Device                    Device{nullptr};
    std::shared_ptr<VulkanSurfaceState> Surface;
    std::weak_ptr<void>                 Window;              // 仅防悬挂, 不参与所有权

    uint64_t                 NextSurfaceGeneration{1};
    std::atomic<EDeviceStatus> DeviceStatus{EDeviceStatus::Ready};
    // 实际经 vkCreateDevice 启用的能力位(而非硬件原始支持)
    DeviceFeatures           EnabledFeatures{};
    BackendCapabilities      EnabledCapabilities{};
    // 版本 + 扩展 + 特性的集中协商结果
    VulkanFeatureSet         FeatureSet{};

    uint32_t GraphicsQueueFamilyIndex{UINT32_MAX};
    uint32_t ComputeQueueFamilyIndex{UINT32_MAX};
    uint32_t CopyQueueFamilyIndex{UINT32_MAX};
    uint32_t PresentQueueFamilyIndex{UINT32_MAX};

    // 动态加载器(vulkan-1.dll); 实例创建后其函数指针已复制进实例派发器,
    // 故可以最先析构.
    vk::raii::Context Loader;
};

using VulkanContextPtr = std::shared_ptr<VulkanContext>;

} // namespace pictor::rhi
