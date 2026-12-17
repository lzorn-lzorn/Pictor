// VulkanMemoryAllocator.hpp — 页式显存子分配器.
//
// 一块 VkDeviceMemory 一页(DeviceLocal 64 MiB / HostVisible 16 MiB);
// 页内按 best-fit 切子分配, 释放即合并相邻空闲区间; 大资源/要求 dedicated 的
// 资源获得私有页; HostVisible 页构造时整页持久映射, map/unmap 只做记账。
// 缓冲走子分配, 图像恒专用分配(placed image 走 VulkanTransientHeap)。

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "Rhi.hpp"

namespace pictor::rhi {

class VulkanDevice;

// 一页显存(一个 VkDeviceMemory)+ 排序空闲区间表
class VulkanMemoryBlock final {
public:
    VulkanMemoryBlock(VulkanDevice &Device, DeviceSizeType Size, uint32_t MemoryTypeIndex,
                      vk::MemoryPropertyFlags Properties, bool NeedDeviceAddress);
    ~VulkanMemoryBlock();

    VulkanMemoryBlock(const VulkanMemoryBlock &) = delete;
    VulkanMemoryBlock &operator=(const VulkanMemoryBlock &) = delete;

    // best-fit: 返回对齐后的偏移; 放不下返回 std::nullopt
    [[nodiscard]] std::optional<DeviceSizeType> trySuballocate(DeviceSizeType Size, DeviceSizeType Alignment);
    void free(DeviceSizeType Offset, DeviceSizeType Size);
    [[nodiscard]] bool isFullyFree() const;

    [[nodiscard]] vk::DeviceMemory vkMemory() const noexcept { return *Memory; }
    [[nodiscard]] uint32_t memoryTypeIndex() const noexcept { return MemoryTypeIndex; }
    [[nodiscard]] DeviceSizeType size() const noexcept { return Size; }
    [[nodiscard]] bool isHostVisible() const noexcept { return HostVisible; }
    [[nodiscard]] void *hostPointer() const noexcept { return HostPointer; }

private:
    struct Range {
        DeviceSizeType Begin{0}, End{0};
    };

    vk::raii::DeviceMemory Memory{nullptr};
    uint32_t     MemoryTypeIndex = 0;
    DeviceSizeType Size = 0;
    bool         HostVisible = false;
    bool         HostCoherent = false;
    void        *HostPointer = nullptr;
    mutable std::mutex Mutex;
    std::vector<Range> FreeRanges;
};

// 子分配视图: 资源(缓冲)持有; release() 只归还区间, 页随引用计数释放
class VulkanMemoryAllocation final {
public:
    ~VulkanMemoryAllocation();

    VulkanMemoryAllocation(const VulkanMemoryAllocation &) = delete;
    VulkanMemoryAllocation &operator=(const VulkanMemoryAllocation &) = delete;

    [[nodiscard]] void *map(DeviceSizeType Offset = 0, DeviceSizeType Size = 0);
    void unmap();
    void flush(DeviceSizeType Offset, DeviceSizeType Size);
    void invalidate(DeviceSizeType Offset, DeviceSizeType Size);
    void release();

    [[nodiscard]] vk::DeviceMemory vkMemory() const noexcept { return Block->vkMemory(); }
    [[nodiscard]] DeviceSizeType offset() const noexcept { return Offset; }
    [[nodiscard]] DeviceSizeType reservedSize() const noexcept { return ReservedSize; }
    [[nodiscard]] void *hostPointer() const noexcept { return HostPointer; }
    [[nodiscard]] bool isHostVisible() const noexcept { return Block->isHostVisible(); }
    [[nodiscard]] bool isReleased() const noexcept { return Released; }

    // make_shared 需要公有构造(经 VulkanMemoryAllocator::allocate 使用)
    VulkanMemoryAllocation(std::shared_ptr<VulkanMemoryBlock> InBlock, DeviceSizeType InOffset,
                           DeviceSizeType InReservedSize, VulkanDevice *InDevice, DeviceSizeType InAtomSize);

private:
    std::shared_ptr<VulkanMemoryBlock> Block;
    VulkanDevice *Device = nullptr;
    DeviceSizeType Offset{0};
    DeviceSizeType ReservedSize{0};
    DeviceSizeType NonCoherentAtomSize{1};
    void        *HostPointer{nullptr};
    bool         Released{false};
};

// 设备持有的页分配器(缓冲子分配; 线程安全)
class VulkanMemoryAllocator final {
public:
    explicit VulkanMemoryAllocator(VulkanDevice &Device);
    ~VulkanMemoryAllocator();

    VulkanMemoryAllocator(const VulkanMemoryAllocator &) = delete;
    VulkanMemoryAllocator &operator=(const VulkanMemoryAllocator &) = delete;

    [[nodiscard]] std::shared_ptr<VulkanMemoryAllocation> allocate(
        uint32_t MemoryTypeIndex,
        DeviceSizeType Size,
        DeviceSizeType Alignment,
        vk::MemoryPropertyFlags Properties,
        DeviceSizeType NonCoherentAtomSize,
        bool NeedDeviceAddress);

    // waitIdle 后回收完全空闲的页(资源被延迟释放后调用)
    void releaseCachedPages();
    void clear();

private:
    VulkanDevice *Device = nullptr;   // 裸指针: 分配器由设备持有
    std::mutex Mutex;
    std::vector<std::shared_ptr<VulkanMemoryBlock>> Pages;
};

} // namespace pictor::rhi
