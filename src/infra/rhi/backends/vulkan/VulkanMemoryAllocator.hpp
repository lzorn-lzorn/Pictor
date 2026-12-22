// VulkanMemoryAllocator.hpp — 页式显存子分配器.
//
// 一块 VkDeviceMemory 一页(DeviceLocal 64 MiB / HostVisible 16 MiB);
// 页内按 best-fit 切子分配, 释放即合并相邻空闲区间; 大资源/要求 dedicated 的
// 资源获得私有页; HostVisible 页构造时整页持久映射, map/unmap 只做记账。
// 缓冲走子分配, 图像恒专用分配(placed image 走 VulkanTransientHeap)。
//
// defrag(碎片整理): waitIdle 语境下把 DeviceLocal 页上的缓冲子分配经 GPU
// 拷贝搬移到更紧凑的页(或新页), 随后整页回收旧页。HostVisible 页(整页持久
// 映射, 外部持有映射指针)与图像(专用分配)/TransientHeap(独立别名堆)不参与;
// 完整安全论证见 VulkanMemoryAllocator::defragment 实现。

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
    [[nodiscard]] DeviceSizeType freeBytes() const;   // 空闲字节合计(defrag 碎片统计用)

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
    [[nodiscard]] bool isReleased() const noexcept { return Released.load(std::memory_order_relaxed); }

    // ---- defrag 支持(仅 createBuffer 子分配路径登记; placed 缓冲无本对象) ----
    // 登记 VkBuffer 句柄/用途位/实际缓冲大小(重绑与拷贝判定需要)
    void attachBuffer(vk::Buffer InBuffer, vk::BufferUsageFlags InUsage, DeviceSizeType InBufferSize);
    // 迁入新区间: 旧区间归还旧页、重指新区块. 前置: 调用方持分配器锁、GPU
    // 空闲、缓冲已完成 vkBindBufferMemory 重绑且内容已拷贝(见 defragment).
    void retarget(std::shared_ptr<VulkanMemoryBlock> InBlock, DeviceSizeType InOffset);

    [[nodiscard]] const std::shared_ptr<VulkanMemoryBlock> &block() const noexcept { return Block; }
    [[nodiscard]] vk::Buffer vkBuffer() const noexcept { return BoundBuffer; }
    [[nodiscard]] vk::BufferUsageFlags bufferUsage() const noexcept { return BufferUsage; }
    [[nodiscard]] DeviceSizeType bufferSize() const noexcept { return BufferSize; }
    [[nodiscard]] DeviceSizeType alignment() const noexcept { return Alignment; }

    // make_shared 需要公有构造(经 VulkanMemoryAllocator::allocate 使用)
    VulkanMemoryAllocation(std::shared_ptr<VulkanMemoryBlock> InBlock, DeviceSizeType InOffset,
                           DeviceSizeType InReservedSize, VulkanDevice *InDevice, DeviceSizeType InAtomSize,
                           DeviceSizeType InAlignment, std::mutex &InAllocatorMutex);

private:
    std::shared_ptr<VulkanMemoryBlock> Block;
    VulkanDevice *Device = nullptr;
    // 分配器互斥锁: release/attachBuffer/retarget 与 defrag/allocate 串行化
    // (锁序: 分配器 → 页). 分配器由设备持有, 引擎契约设备长于资源, 指针恒有效.
    std::mutex *AllocatorMutex = nullptr;
    DeviceSizeType Offset{0};
    DeviceSizeType ReservedSize{0};
    DeviceSizeType NonCoherentAtomSize{1};
    DeviceSizeType Alignment{1};   // 缓冲显存需求对齐(重绑偏移必须满足)
    void        *HostPointer{nullptr};
    // defrag 登记字段(仅子分配路径登记; 同一 VkBuffer 只登记一次)
    vk::Buffer BoundBuffer{nullptr};
    vk::BufferUsageFlags BufferUsage{};
    DeviceSizeType BufferSize{0};
    std::atomic<bool> Released{false};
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

    // ---- defrag(碎片整理) ----
    struct DefragStats {
        size_t MovedCount{0};    // 成功搬移的分配数
        uint64_t FreedBytes{0};  // 整页释放的字节数
        size_t SkippedCount{0};  // 跳过的分配数(缺 Transfer 位 / DeviceAddress / 放置或提交失败回滚)
    };
    // 前置: GPU 空闲且无并发 GPU 提交(引擎在 VulkanDevice::waitIdle 内调用).
    // 内部含廉价快速路径(碎片字节 < 阈值直接返回); 异常不外抛(内部回滚).
    [[nodiscard]] DefragStats defragment();
    // 最近一次 defrag 入口/出口重算的 DeviceLocal 碎片字节统计(观测用)
    [[nodiscard]] uint64_t fragmentedDeviceLocalBytes() const noexcept {
        return FragmentedDeviceLocalBytes.load(std::memory_order_relaxed);
    }

private:
    void purgeFullyFreePagesLocked();       // 需持 Mutex; 与 releaseCachedPages 同判定
    void purgeExpiredAllocationsLocked();   // 清理已析构分配对象的 weak 登记
    [[nodiscard]] DefragStats defragmentInternal();   // 实际算法(持锁; 内部回滚)

    VulkanDevice *Device = nullptr;   // 裸指针: 分配器由设备持有
    std::mutex Mutex;
    std::vector<std::shared_ptr<VulkanMemoryBlock>> Pages;
    // 存活子分配登记(weak: 所有权在资源侧; 供 defrag 枚举页内存活分配)
    std::vector<std::weak_ptr<VulkanMemoryAllocation>> LiveAllocations;
    // DeviceLocal 碎片字节统计: defrag 入口/出口整表重算而非增量维护 ——
    // 增量维护需在试分配撤销/延迟释放等路径上逐点调整, 易漂移; 重算
    // O(页数), 在 waitIdle 语境可忽略.
    std::atomic<uint64_t> FragmentedDeviceLocalBytes{0};
};

} // namespace pictor::rhi
