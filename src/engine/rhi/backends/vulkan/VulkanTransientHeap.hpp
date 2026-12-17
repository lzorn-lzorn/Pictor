// VulkanTransientHeap.hpp — 显存别名堆(RDG 瞬态资源).
//
// 一段大块 VkDeviceMemory 供"时间上不重叠"的资源复用(placed resource):
// 别名资源须带 VK_IMAGE_CREATE_ALIAS_BIT, 复用点由引擎插入 oldLayout=UNDEFINED
// 的布局转换。创建失败返回 nullptr, 引擎回退逐资源独立分配。

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;

class VulkanTransientHeap final : public RTransientHeap {
public:
    // 失败返回 nullptr(而非抛出)
    [[nodiscard]] static std::shared_ptr<VulkanTransientHeap> create(VulkanDevice &Device,
                                                                     const TransientHeapDescriptor &Desc);
    // make_shared 需要公有构造(经 create 使用, 勿直接构造)
    VulkanTransientHeap(VulkanDevice &Device, const TransientHeapDescriptor &Desc,
                        vk::raii::DeviceMemory &&InMemory, uint32_t InMemoryTypeIndex);
    ~VulkanTransientHeap() override;

    VulkanTransientHeap(const VulkanTransientHeap &) = delete;
    VulkanTransientHeap &operator=(const VulkanTransientHeap &) = delete;

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] DeviceSizeType getSize() const noexcept override { return Size; }
    [[nodiscard]] std::optional<DeviceSizeType> suballocate(DeviceSizeType Size, DeviceSizeType Alignment) override;
    void releaseSuballocation(DeviceSizeType Offset, DeviceSizeType Size) override;
    [[nodiscard]] void *getNativeHandle() const noexcept override;

    // 内部
    [[nodiscard]] vk::DeviceMemory vkMemory() const noexcept { return *Memory; }
    [[nodiscard]] uint32_t memoryTypeIndex() const noexcept { return MemoryTypeIndex; }

private:
    struct Range {
        DeviceSizeType Begin{0}, End{0};
    };

    VulkanDevice *Device = nullptr;
    DeviceSizeType Size = 0;
    vk::raii::DeviceMemory Memory{nullptr};
    uint32_t MemoryTypeIndex = 0;
    mutable std::mutex Mutex;
    std::vector<Range> FreeRanges;   // first-fit + 合并
};

} // namespace pictor::rhi
