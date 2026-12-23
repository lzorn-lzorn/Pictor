// VulkanTransientHeap.cpp — 显存别名堆实现(first-fit + 释放合并).

#include "VulkanTransientHeap.hpp"
#include "VulkanDevice.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace pictor::rhi {

std::shared_ptr<VulkanTransientHeap> VulkanTransientHeap::create(VulkanDevice &Device,
                                                                 const TransientHeapDescriptor &Desc) {
    if (Desc.Size == 0) {
        return nullptr;
    }
    try {
        // 内存类型: 优先满足 RequiredProperties, 无 TypeBits 约束时全类型可候选
        const uint32_t TypeBits = Desc.MemoryTypeBits != 0 ? Desc.MemoryTypeBits : ~0u;
        vk::MemoryPropertyFlags Required{};
        if (Desc.RequiredProperties.hasAny(EMemoryProperty_t::DeviceLocal)) Required |= vk::MemoryPropertyFlagBits::eDeviceLocal;
        if (Desc.RequiredProperties.hasAny(EMemoryProperty_t::HostVisible)) Required |= vk::MemoryPropertyFlagBits::eHostVisible;
        if (Desc.RequiredProperties.hasAny(EMemoryProperty_t::HostCoherent)) Required |= vk::MemoryPropertyFlagBits::eHostCoherent;
        if (Desc.RequiredProperties.hasAny(EMemoryProperty_t::HostCached)) Required |= vk::MemoryPropertyFlagBits::eHostCached;
        if (!Required) {
            Required = vk::MemoryPropertyFlagBits::eDeviceLocal;
        }
        const uint32_t Index = Device.findMemoryType(TypeBits, Required,
                                                     vk::MemoryPropertyFlagBits::eDeviceLocal);
        vk::raii::DeviceMemory Memory = Device.handle().allocateMemory({ Desc.Size, Index });
        return std::make_shared<VulkanTransientHeap>(Device, Desc, std::move(Memory), Index);
    } catch (...) {
        return nullptr;   // 引擎回退独立分配
    }
}

VulkanTransientHeap::VulkanTransientHeap(VulkanDevice &InDevice, const TransientHeapDescriptor &Desc,
                                         vk::raii::DeviceMemory &&InMemory, uint32_t InMemoryTypeIndex)
    : Device(&InDevice), Size(Desc.Size), Memory(std::move(InMemory)), MemoryTypeIndex(InMemoryTypeIndex) {
    FreeRanges.push_back({ 0, Size });
}

VulkanTransientHeap::~VulkanTransientHeap() = default;

RDevice &VulkanTransientHeap::getDevice() const noexcept {
    return *Device;
}

std::optional<DeviceSizeType> VulkanTransientHeap::suballocate(DeviceSizeType RequestedSize, DeviceSizeType Alignment) {
    std::lock_guard Lock(Mutex);
    if (Alignment < 1) {
        Alignment = 1;
    }
    // 评审修复: 0 尺寸分配会产生零长区间并污染空闲表(合并/边界退化);
    // 调用方语义错误, 防御性拒绝。
    if (RequestedSize == 0) {
        std::fprintf(stderr, "[vulkan] TransientHeap::suballocate: 拒绝 0 尺寸分配\n");
        return std::nullopt;
    }
    // first-fit
    for (auto It = FreeRanges.begin(); It != FreeRanges.end(); ++It) {
        const DeviceSizeType Aligned = (It->Begin + Alignment - 1) / Alignment * Alignment;
        if (Aligned < It->Begin || Aligned >= It->End) {
            continue;
        }
        if (It->End - Aligned < RequestedSize) {
            continue;
        }
        const DeviceSizeType End = Aligned + RequestedSize;
        if (It->Begin == Aligned && It->End == End) {
            FreeRanges.erase(It);
        } else if (It->Begin == Aligned) {
            It->Begin = End;
        } else {
            // 分裂
            const DeviceSizeType OldBegin = It->Begin;
            It->Begin = End;
            FreeRanges.insert(It, { OldBegin, Aligned });
        }
        return Aligned;
    }
    return std::nullopt;
}

void VulkanTransientHeap::releaseSuballocation(DeviceSizeType Offset, DeviceSizeType Size) {
    if (Size == 0) {
        return;
    }
    std::lock_guard Lock(Mutex);
    Range R{ Offset, Offset + Size };
    auto It = std::lower_bound(FreeRanges.begin(), FreeRanges.end(), R,
                               [](const Range &A, const Range &B) { return A.Begin < B.Begin; });
    // 与 VulkanMemoryBlock::free 同一缺陷: erase 后解引用失效迭代器.
    // 用下标追踪位置, 每次修改后重新定位.
    size_t Index = static_cast<size_t>(It - FreeRanges.begin());
    FreeRanges.insert(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index), R);
    if (Index > 0 && FreeRanges[Index - 1].End == FreeRanges[Index].Begin) {
        FreeRanges[Index].Begin = FreeRanges[Index - 1].Begin;
        FreeRanges.erase(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index - 1));
        --Index;
    }
    if (Index + 1 < FreeRanges.size() && FreeRanges[Index].End == FreeRanges[Index + 1].Begin) {
        FreeRanges[Index].End = FreeRanges[Index + 1].End;
        FreeRanges.erase(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index + 1));
    }
}

void *VulkanTransientHeap::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkDeviceMemory>(*Memory));
}

} // namespace pictor::rhi
