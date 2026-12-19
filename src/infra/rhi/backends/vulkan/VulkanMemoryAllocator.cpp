// VulkanMemoryAllocator.cpp — 页式显存子分配实现.

#include "VulkanMemoryAllocator.hpp"
#include "VulkanDevice.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {
// DeviceLocal 页 64 MiB / 其余(HostVisible)页 16 MiB
constexpr DeviceSizeType DeviceLocalPageSize = 64ull * 1024 * 1024;
constexpr DeviceSizeType HostVisiblePageSize = 16ull * 1024 * 1024;

[[nodiscard]] DeviceSizeType roundUp(DeviceSizeType Value, DeviceSizeType Alignment) {
    if (Alignment <= 1) {
        return Value;
    }
    return (Value + Alignment - 1) / Alignment * Alignment;
}
} // namespace

// ===========================================================================
// VulkanMemoryBlock
// ===========================================================================

VulkanMemoryBlock::VulkanMemoryBlock(VulkanDevice &Device, DeviceSizeType InSize, uint32_t InMemoryTypeIndex,
                                     vk::MemoryPropertyFlags Properties, bool NeedDeviceAddress)
    : MemoryTypeIndex(InMemoryTypeIndex), Size(InSize),
      HostVisible((Properties & vk::MemoryPropertyFlagBits::eHostVisible) == vk::MemoryPropertyFlagBits::eHostVisible),
      HostCoherent((Properties & vk::MemoryPropertyFlagBits::eHostCoherent) == vk::MemoryPropertyFlagBits::eHostCoherent) {
    vk::MemoryAllocateFlagsInfo FlagsInfo{};
    if (NeedDeviceAddress) {
        FlagsInfo.setFlags(vk::MemoryAllocateFlagBits::eDeviceAddress);
    }
    vk::MemoryAllocateInfo Info(InSize, InMemoryTypeIndex);
    if (NeedDeviceAddress) {
        Info.setPNext(&FlagsInfo);
    }
    Memory = Device.handle().allocateMemory(Info);
    if (HostVisible) {
        HostPointer = Memory.mapMemory(0, VK_WHOLE_SIZE, {});
    }
    FreeRanges.push_back({ 0, Size });
}

VulkanMemoryBlock::~VulkanMemoryBlock() {
    if (HostPointer) {
        Memory.unmapMemory();
        HostPointer = nullptr;
    }
}

std::optional<DeviceSizeType> VulkanMemoryBlock::trySuballocate(DeviceSizeType RequestedSize, DeviceSizeType Alignment) {
    std::lock_guard Lock(Mutex);
    if (RequestedSize == 0 || RequestedSize > Size) {
        return std::nullopt;
    }
    // best-fit: 在能满足对齐与尺寸的空闲区间里选浪费最小的
    size_t BestIndex = SIZE_MAX;
    DeviceSizeType BestOffset = 0, BestWaste = UINT64_MAX;
    for (size_t I = 0; I < FreeRanges.size(); ++I) {
        const auto &R = FreeRanges[I];
        const DeviceSizeType Aligned = roundUp(R.Begin, Alignment);
        if (Aligned < R.Begin || Aligned >= R.End) {
            continue;
        }
        const DeviceSizeType Available = R.End - Aligned;
        if (Available < RequestedSize) {
            continue;
        }
        const DeviceSizeType Waste = Available - RequestedSize;
        if (Waste < BestWaste) {
            BestWaste = Waste;
            BestIndex = I;
            BestOffset = Aligned;
        }
    }
    if (BestIndex == SIZE_MAX) {
        return std::nullopt;
    }
    Range &R = FreeRanges[BestIndex];
    const DeviceSizeType End = BestOffset + RequestedSize;
    if (R.Begin == BestOffset && R.End == End) {
        FreeRanges.erase(FreeRanges.begin() + static_cast<std::ptrdiff_t>(BestIndex));
    } else if (R.Begin == BestOffset) {
        R.Begin = End;
    } else if (R.End == End) {
        R.End = BestOffset;
    } else {
        // 分裂: 先保存旧区间(insert 可能重分配, R 引用随即失效).
        const Range Tail{ End, R.End };
        const DeviceSizeType OldBegin = R.Begin;
        FreeRanges.insert(FreeRanges.begin() + static_cast<std::ptrdiff_t>(BestIndex), { OldBegin, BestOffset });
        FreeRanges[BestIndex + 1] = Tail;
    }
    return BestOffset;
}

void VulkanMemoryBlock::free(DeviceSizeType Offset, DeviceSizeType Size) {
    if (Size == 0) {
        return;
    }
    std::lock_guard Lock(Mutex);
    Range R{ Offset, Offset + Size };
    // 插入保持有序
    auto It = std::lower_bound(FreeRanges.begin(), FreeRanges.end(), R,
                               [](const Range &A, const Range &B) { return A.Begin < B.Begin; });
    // 用下标而非迭代器追踪插入位置: erase/insert 会使迭代器失效, 原实现
    // erase(Prev) 后用 *It 解引用失效迭代器(MSVC Debug 断言 invalidated
    // vector iterator), 且在合并时越界. 下标在每次修改后重新换算.
    size_t Index = static_cast<size_t>(It - FreeRanges.begin());
    FreeRanges.insert(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index), R);
    // 与前驱合并
    if (Index > 0 && FreeRanges[Index - 1].End == FreeRanges[Index].Begin) {
        FreeRanges[Index].Begin = FreeRanges[Index - 1].Begin;
        FreeRanges.erase(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index - 1));
        --Index;
    }
    // 与后继合并
    if (Index + 1 < FreeRanges.size() && FreeRanges[Index].End == FreeRanges[Index + 1].Begin) {
        FreeRanges[Index].End = FreeRanges[Index + 1].End;
        FreeRanges.erase(FreeRanges.begin() + static_cast<std::ptrdiff_t>(Index + 1));
    }
}

bool VulkanMemoryBlock::isFullyFree() const {
    std::lock_guard Lock(Mutex);
    return FreeRanges.size() == 1 && FreeRanges[0].Begin == 0 && FreeRanges[0].End == Size;
}

// ===========================================================================
// VulkanMemoryAllocation
// ===========================================================================

VulkanMemoryAllocation::VulkanMemoryAllocation(std::shared_ptr<VulkanMemoryBlock> InBlock,
                                               DeviceSizeType InOffset, DeviceSizeType InReservedSize,
                                               VulkanDevice *InDevice, DeviceSizeType InAtomSize)
    : Block(std::move(InBlock)), Device(InDevice), Offset(InOffset), ReservedSize(InReservedSize),
      NonCoherentAtomSize(std::max<DeviceSizeType>(1, InAtomSize)), HostPointer(nullptr) {
    if (Block->isHostVisible()) {
        HostPointer = static_cast<std::byte *>(Block->hostPointer()) + Offset;
    }
}

VulkanMemoryAllocation::~VulkanMemoryAllocation() {
    release();
}

void *VulkanMemoryAllocation::map(DeviceSizeType InOffset, DeviceSizeType Size) {
    if (!HostPointer) {
        throw std::runtime_error("VulkanMemoryAllocation::map: 非主机可见内存不可映射");
    }
    if (InOffset > ReservedSize || Size > ReservedSize - InOffset) {
        throw std::out_of_range("VulkanMemoryAllocation::map: 范围越界");
    }
    return static_cast<std::byte *>(HostPointer) + InOffset;
}

void VulkanMemoryAllocation::unmap() {
    // 整页持久映射: unmap 为 no-op
}

void VulkanMemoryAllocation::flush(DeviceSizeType InOffset, DeviceSizeType Size) {
    if (!HostPointer) {
        return;
    }
    // 主机一致内存无需 flush
    const auto Props = Device->memoryProperties().memoryTypes[Block->memoryTypeIndex()].propertyFlags;
    if (Props & vk::MemoryPropertyFlagBits::eHostCoherent) {
        return;
    }
    if (InOffset > ReservedSize) {
        return;
    }
    const DeviceSizeType End = Size == 0 ? ReservedSize : std::min(ReservedSize, InOffset + Size);
    const DeviceSizeType AlignedBegin = (InOffset / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType AlignedEnd = ((End + NonCoherentAtomSize - 1) / NonCoherentAtomSize) * NonCoherentAtomSize;
    const vk::MappedMemoryRange Range{ Block->vkMemory(), Offset + AlignedBegin,
                                       std::min(Block->size() - Offset, AlignedEnd - AlignedBegin) };
    Device->handle().flushMappedMemoryRanges(vk::ArrayProxy<const vk::MappedMemoryRange>(Range));
}

void VulkanMemoryAllocation::invalidate(DeviceSizeType InOffset, DeviceSizeType Size) {
    if (!HostPointer) {
        return;
    }
    const auto Props = Device->memoryProperties().memoryTypes[Block->memoryTypeIndex()].propertyFlags;
    if (Props & vk::MemoryPropertyFlagBits::eHostCoherent) {
        return;
    }
    if (InOffset > ReservedSize) {
        return;
    }
    const DeviceSizeType End = Size == 0 ? ReservedSize : std::min(ReservedSize, InOffset + Size);
    const DeviceSizeType AlignedBegin = (InOffset / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType AlignedEnd = ((End + NonCoherentAtomSize - 1) / NonCoherentAtomSize) * NonCoherentAtomSize;
    const vk::MappedMemoryRange Range{ Block->vkMemory(), Offset + AlignedBegin,
                                       std::min(Block->size() - Offset, AlignedEnd - AlignedBegin) };
    Device->handle().invalidateMappedMemoryRanges(vk::ArrayProxy<const vk::MappedMemoryRange>(Range));
}

void VulkanMemoryAllocation::release() {
    if (Released) {
        return;
    }
    Released = true;
    Block->free(Offset, ReservedSize);
}

// ===========================================================================
// VulkanMemoryAllocator
// ===========================================================================

VulkanMemoryAllocator::VulkanMemoryAllocator(VulkanDevice &InDevice) : Device(&InDevice) {
}

VulkanMemoryAllocator::~VulkanMemoryAllocator() {
    clear();
}

void VulkanMemoryAllocator::clear() {
    std::lock_guard Lock(Mutex);
    Pages.clear();
}

std::shared_ptr<VulkanMemoryAllocation> VulkanMemoryAllocator::allocate(
    uint32_t MemoryTypeIndex, DeviceSizeType Size, DeviceSizeType Alignment,
    vk::MemoryPropertyFlags Properties, DeviceSizeType NonCoherentAtomSize, bool NeedDeviceAddress) {
    const DeviceSizeType AlignedSize = roundUp(Size, Alignment);
    const DeviceSizeType Reserved = roundUp(AlignedSize, std::max<DeviceSizeType>(1, NonCoherentAtomSize));
    const bool HostVisible = (Properties & vk::MemoryPropertyFlagBits::eHostVisible) == vk::MemoryPropertyFlagBits::eHostVisible;
    const DeviceSizeType PageSize = HostVisible ? HostVisiblePageSize : DeviceLocalPageSize;

    std::shared_ptr<VulkanMemoryBlock> Target;
    DeviceSizeType Offset = 0;
    {
        std::lock_guard Lock(Mutex);
        // 在兼容页中找 best-fit
        DeviceSizeType BestWaste = UINT64_MAX;
        for (const auto &Page : Pages) {
            if (Page->memoryTypeIndex() != MemoryTypeIndex) {
                continue;
            }
            if (Page->size() < PageSize && !Page->isFullyFree()) {
                continue;
            }
            const auto MaybeOffset = Page->trySuballocate(Reserved, Alignment);
            if (MaybeOffset) {
                const DeviceSizeType Waste = PageSize - *MaybeOffset - Reserved;
                if (Waste < BestWaste) {
                    BestWaste = Waste;
                    Target = Page;
                    Offset = *MaybeOffset;
                } else {
                    Page->free(*MaybeOffset, Reserved);   // 撤销试分配
                }
            }
        }
        if (!Target) {
            // 建新页(尺寸 = 页大小, 大资源独立一页)
            const DeviceSizeType BlockSize = Reserved > PageSize ? Reserved : PageSize;
            auto Page = std::make_shared<VulkanMemoryBlock>(*Device, BlockSize, MemoryTypeIndex,
                                                            Properties, NeedDeviceAddress);
            Offset = Page->trySuballocate(Reserved, Alignment).value();
            Pages.push_back(Page);
            Target = std::move(Page);
        }
    }
    return std::make_shared<VulkanMemoryAllocation>(std::move(Target), Offset, Reserved, Device, NonCoherentAtomSize);
}

void VulkanMemoryAllocator::releaseCachedPages() {
    std::lock_guard Lock(Mutex);
    std::erase_if(Pages, [](const std::shared_ptr<VulkanMemoryBlock> &Page) {
        return Page.use_count() == 1 && Page->isFullyFree();
    });
}

} // namespace pictor::rhi
