// VulkanTransientHeap.cpp — 显存别名堆实现(first-fit + 释放合并).

#include "VulkanTransientHeap.hpp"
#include "VulkanDevice.hpp"

#include <algorithm>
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
        if (Desc.RequiredProperties.has(EMemoryProperty_t::DeviceLocal)) Required |= vk::MemoryPropertyFlagBits::eDeviceLocal;
        if (Desc.RequiredProperties.has(EMemoryProperty_t::HostVisible)) Required |= vk::MemoryPropertyFlagBits::eHostVisible;
        if (Desc.RequiredProperties.has(EMemoryProperty_t::HostCoherent)) Required |= vk::MemoryPropertyFlagBits::eHostCoherent;
        if (Desc.RequiredProperties.has(EMemoryProperty_t::HostCached)) Required |= vk::MemoryPropertyFlagBits::eHostCached;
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
    It = FreeRanges.insert(It, R);
    if (It != FreeRanges.begin()) {
        auto Prev = It - 1;
        if (Prev->End == It->Begin) {
            It->Begin = Prev->Begin;
            FreeRanges.erase(Prev);
            It = std::lower_bound(FreeRanges.begin(), FreeRanges.end(), *It,
                                  [](const Range &A, const Range &B) { return A.Begin < B.Begin; });
        }
    }
    if (It + 1 != FreeRanges.end()) {
        auto Next = It + 1;
        if (It->End == Next->Begin) {
            It->End = Next->End;
            FreeRanges.erase(Next);
        }
    }
}

void *VulkanTransientHeap::getNativeHandle() const noexcept {
    return toVoidHandle(static_cast<VkDeviceMemory>(*Memory));
}

} // namespace pictor::rhi
