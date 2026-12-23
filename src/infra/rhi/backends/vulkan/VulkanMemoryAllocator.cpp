// VulkanMemoryAllocator.cpp — 页式显存子分配实现.
//
// 附带 defrag(碎片整理): waitIdle 语境下把 DeviceLocal 页上的缓冲子分配
// 经 GPU 拷贝搬移到更紧凑的页(或新页), 随后整页回收旧页; HostVisible /
// 图像 / TransientHeap 不参与, 完整安全论证见 defragmentInternal 开头注释.

#include "VulkanMemoryAllocator.hpp"
#include "VulkanDevice.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {
// DeviceLocal 页 64 MiB / 其余(HostVisible)页 16 MiB
constexpr DeviceSizeType DeviceLocalPageSize = 64ull * 1024 * 1024;
constexpr DeviceSizeType HostVisiblePageSize = 16ull * 1024 * 1024;

// ---- defrag 策略常量 ----
// 快速路径: DeviceLocal 碎片字节合计低于该阈值时不整理(避免频繁搬移开销)
constexpr DeviceSizeType DefragMinFragmentedBytes = 16ull * 1024 * 1024;
// 候选页空闲率阈值: 空闲字节 > 页尺寸 × Num/Den, 即空闲率超过 1/4
constexpr uint64_t DefragMinFreeRatioNum = 1;
constexpr uint64_t DefragMinFreeRatioDen = 4;

[[nodiscard]] DeviceSizeType roundUp(DeviceSizeType Value, DeviceSizeType Alignment) {
    if (Alignment <= 1) {
        return Value;
    }
    return (Value + Alignment - 1) / Alignment * Alignment;
}

// defrag 单次搬移记录(源分配保活 + 目标区间 + 中转缓冲)
struct Move {
    std::shared_ptr<VulkanMemoryAllocation> Alloc;   // 保活: 记录存在期间分配不可析构
    std::shared_ptr<VulkanMemoryBlock> DstBlock;     // 目标页(新区间已预留)
    DeviceSizeType DstOffset = 0;
    vk::Buffer Source{nullptr};                      // 源 VkBuffer(非拥有句柄)
    vk::raii::Buffer Temp{nullptr};                  // 中转缓冲: 先绑定新区间承接拷贝
    bool Bound = false;                              // 已完成 vkBindBufferMemory 重绑(commit 标记)
};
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

DeviceSizeType VulkanMemoryBlock::freeBytes() const {
    std::lock_guard Lock(Mutex);
    DeviceSizeType Sum = 0;
    for (const auto &R : FreeRanges) {
        Sum += R.End - R.Begin;
    }
    return Sum;
}

// ===========================================================================
// VulkanMemoryAllocation
// ===========================================================================

VulkanMemoryAllocation::VulkanMemoryAllocation(std::shared_ptr<VulkanMemoryBlock> InBlock,
                                               DeviceSizeType InOffset, DeviceSizeType InReservedSize,
                                               VulkanDevice *InDevice, DeviceSizeType InAtomSize,
                                               DeviceSizeType InAlignment, std::mutex &InAllocatorMutex)
    : Block(std::move(InBlock)), Device(InDevice), AllocatorMutex(&InAllocatorMutex),
      Offset(InOffset), ReservedSize(InReservedSize),
      NonCoherentAtomSize(std::max<DeviceSizeType>(1, InAtomSize)), Alignment(InAlignment),
      HostPointer(nullptr) {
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
    // 评审修复: 范围按"块内绝对偏移"对齐 —— 子分配的块内起点 Offset 未必是
    // nonCoherentAtomSize 倍数, 原实现 Offset+AlignedBegin 仍不对齐
    // (VUID-vkFlushMappedMemoryRanges-00687), 且长度口径混杂; 现按绝对区间
    // 向下/向上对齐到原子粒度并钳到块边界。
    const DeviceSizeType AbsBegin = Offset + InOffset;
    const DeviceSizeType AbsEnd = Size == 0
                                      ? Offset + ReservedSize
                                      : std::min(Offset + ReservedSize, AbsBegin + Size);
    const DeviceSizeType AlignedBegin = (AbsBegin / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType AlignedEnd =
        ((AbsEnd + NonCoherentAtomSize - 1) / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType RangeOffset = std::min(AlignedBegin, Block->size());
    const DeviceSizeType RangeEnd = std::min(AlignedEnd, Block->size());
    if (RangeEnd <= RangeOffset) {
        return;
    }
    const vk::MappedMemoryRange Range{ Block->vkMemory(), RangeOffset, RangeEnd - RangeOffset };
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
    // 评审修复: 与 flush 同一对齐修正(块内绝对区间对齐 + 钳块边界)。
    const DeviceSizeType AbsBegin = Offset + InOffset;
    const DeviceSizeType AbsEnd = Size == 0
                                      ? Offset + ReservedSize
                                      : std::min(Offset + ReservedSize, AbsBegin + Size);
    const DeviceSizeType AlignedBegin = (AbsBegin / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType AlignedEnd =
        ((AbsEnd + NonCoherentAtomSize - 1) / NonCoherentAtomSize) * NonCoherentAtomSize;
    const DeviceSizeType RangeOffset = std::min(AlignedBegin, Block->size());
    const DeviceSizeType RangeEnd = std::min(AlignedEnd, Block->size());
    if (RangeEnd <= RangeOffset) {
        return;
    }
    const vk::MappedMemoryRange Range{ Block->vkMemory(), RangeOffset, RangeEnd - RangeOffset };
    Device->handle().invalidateMappedMemoryRanges(vk::ArrayProxy<const vk::MappedMemoryRange>(Range));
}

void VulkanMemoryAllocation::release() {
    // 与 defrag/allocate/releaseCachedPages 串行化(锁序: 分配器 → 页):
    // 防止 "defrag 已预留新区间但尚未重绑" 期间旧区间被并发归还/复用.
    // 分配器由设备持有, 引擎契约设备长于资源, 锁指针恒有效.
    std::lock_guard Lock(*AllocatorMutex);
    if (Released.load(std::memory_order_relaxed)) {
        return;
    }
    Released.store(true, std::memory_order_relaxed);
    Block->free(Offset, ReservedSize);
}

void VulkanMemoryAllocation::attachBuffer(vk::Buffer InBuffer, vk::BufferUsageFlags InUsage,
                                          DeviceSizeType InBufferSize) {
    // 与 defrag 枚举串行化(避免读到半登记的字段)
    std::lock_guard Lock(*AllocatorMutex);
    BoundBuffer = InBuffer;
    BufferUsage = InUsage;
    BufferSize = InBufferSize;
}

void VulkanMemoryAllocation::retarget(std::shared_ptr<VulkanMemoryBlock> InBlock, DeviceSizeType InOffset) {
    // 前置(调用方保证, 本函数不加锁): 持分配器锁 + GPU 空闲 + 缓冲已
    // vkBindBufferMemory 重绑 + 内容已拷贝完成(见 defragmentInternal 论证).
    Block->free(Offset, ReservedSize);   // 旧区间归还旧页(可能使其完全空闲)
    Block = std::move(InBlock);
    Offset = InOffset;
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

    std::shared_ptr<VulkanMemoryAllocation> Result;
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
        Result = std::make_shared<VulkanMemoryAllocation>(std::move(Target), Offset, Reserved, Device,
                                                          NonCoherentAtomSize, Alignment, Mutex);
        // weak 登记存活子分配(defrag 枚举用; 所有权在资源侧)
        LiveAllocations.emplace_back(Result);
    }
    return Result;
}

void VulkanMemoryAllocator::releaseCachedPages() {
    std::lock_guard Lock(Mutex);
    purgeExpiredAllocationsLocked();
    purgeFullyFreePagesLocked();
}

void VulkanMemoryAllocator::purgeFullyFreePagesLocked() {
    std::erase_if(Pages, [](const std::shared_ptr<VulkanMemoryBlock> &Page) {
        return Page.use_count() == 1 && Page->isFullyFree();
    });
}

void VulkanMemoryAllocator::purgeExpiredAllocationsLocked() {
    std::erase_if(LiveAllocations, [](const std::weak_ptr<VulkanMemoryAllocation> &Weak) {
        return Weak.expired();
    });
}

// ===========================================================================
// defrag(碎片整理)
// ===========================================================================

VulkanMemoryAllocator::DefragStats VulkanMemoryAllocator::defragment() {
    // 触发契约: VulkanDevice::waitIdle 末尾调用(含 shutdown 路径 —— 彼时
    // 设备仍有效, 提交线程已停). 本函数不得向外抛异常(shutdown() 为
    // noexcept, waitIdle 若抛出会在其内 terminate), 因此包一层全捕获,
    // 内部算法自身也有逐页回滚.
    try {
        return defragmentInternal();
    } catch (const std::exception &Error) {
        std::fprintf(stderr, "[rhi] defragment: 异常(%s), 本次整理中止\n", Error.what());
        return {};
    } catch (...) {
        std::fprintf(stderr, "[rhi] defragment: 未知异常, 本次整理中止\n");
        return {};
    }
}

VulkanMemoryAllocator::DefragStats VulkanMemoryAllocator::defragmentInternal() {
    // =========================================================================
    // 安全论证(整体契约)
    // -------------------------------------------------------------------------
    // 前置: 调用方保证 GPU 空闲且 defrag 期间无并发 GPU 提交 —— 引擎在
    // VulkanDevice::waitIdle 内触发, 入口处 vkDeviceWaitIdle 已使全部队列
    // 静止; RhiThread 残留的图形队列提交由 withExclusiveQueue 的队列锁
    // 串行化(见 ⑥).
    //
    // 1) vkBindBufferMemory 重绑合法: 规范允许对已绑定缓冲在"不再被设备
    //    使用"时重新绑定到满足其需求的另一段内存(内存类型兼容 + 偏移按
    //    requirements.alignment 对齐 + 尺寸足够). GPU 空闲 + 本函数的拷贝
    //    提交已由 fence 确认完成 ⇒ 缓冲不在使用中; 新区间内存类型与原页
    //    相同(按 MemoryTypeIndex 匹配)、偏移按 max(创建时 Reqs.alignment,
    //    中转缓冲对齐)放置 ⇒ 需求满足. 顺序恒为"先重绑、后归还旧区间",
    //    不存在"已释放内存仍被绑定"的窗口.
    // 2) 缓冲句柄不变: 描述符/绑定组/命令录制引用的都是 VkBuffer 句柄,
    //    重绑只改变其内存基址 ⇒ 全部继续有效. 唯 DeviceAddress 例外 ——
    //    GPU 虚拟地址 = 内存基址 + 偏移, 重绑即失效, 且 VulkanBuffer 已
    //    缓存该地址, 故此类分配跳过并计数.
    // 3) HostVisible 页不搬移: 整页持久映射, 外部持有映射指针(MeshRegistry
    //    直写), 搬移必然产生悬空指针. 候选过滤排除 HostVisible 页; 目标页
    //    与源页同内存类型索引 ⇒ 同属性位 ⇒ 亦恒为 DeviceLocal, 双重排除.
    // 4) 图像不参与: 图像恒专用分配(VulkanImage::Dedicated)或 placed 走
    //    VulkanTransientHeap, 从不经本分配器 ⇒ LiveAllocations 中不存在.
    // 5) TransientHeap 不参与: 独立别名堆(placed 资源时间复用), 与本分配器
    //    无交集, 其区间/别名语义不受影响.
    // 6) 锁模型: 本函数全程持分配器 Mutex. release() 同样先取该锁(锁序:
    //    分配器 → 页, 与 allocate 一致), 因此"预留新区间 → 拷贝 → 重绑"
    //    期间旧区间不会被并发归还/复用; 持锁等待 fence 不会死锁 —— fence
    //    仅依赖 GPU(已空闲)推进, 其他线程至多阻塞在分配器锁上. 图形队列
    //    提交经 withExclusiveQueue 独占队列锁(锁序: 分配器 → 队列);
    //    VulkanQueue 侧始终在解锁后才析构命令列表/资源, 不存在反向取锁,
    //    无死锁环.
    // 7) 延迟析构语义: 只处理"存活且未 Released"的分配(weak 登记 +
    //    isReleased 过滤); 保活由 Move 记录内的 shared_ptr 维持; 旧页整页
    //    释放走与 releaseCachedPages 完全相同的 use_count()==1 && isFullyFree
    //    判定, 不绕过既有生命周期.
    // =========================================================================
    std::lock_guard Lock(Mutex);
    purgeExpiredAllocationsLocked();

    // ① 廉价快速路径: 重算 DeviceLocal 碎片字节合计(空页跳过 —— 常规已被
    //    releaseCachedPages 回收). 低于阈值直接返回, 避免频繁搬移开销.
    uint64_t Fragmented = 0;
    for (const auto &Page : Pages) {
        if (Page->isHostVisible() || Page->isFullyFree()) {
            continue;
        }
        Fragmented += Page->freeBytes();
    }
    FragmentedDeviceLocalBytes.store(Fragmented, std::memory_order_relaxed);
    if (Fragmented < DefragMinFragmentedBytes) {
        return {};
    }

    // ② 候选页: DeviceLocal + 含存活分配 + 空闲率超过 1/4
    std::vector<std::shared_ptr<VulkanMemoryBlock>> Candidates;
    for (const auto &Page : Pages) {
        if (Page->isHostVisible() || Page->isFullyFree()) {
            continue;
        }
        if (Page->freeBytes() * DefragMinFreeRatioDen > Page->size() * DefragMinFreeRatioNum) {
            Candidates.push_back(Page);
        }
    }

    DefragStats Stats;
    for (auto &Page : Candidates) {
        VulkanMemoryBlock *RawOld = Page.get();   // 旧页裸指针(本地引用释放后仍可经 Pages 访问)
        const uint32_t TypeIndex = RawOld->memoryTypeIndex();
        std::vector<Move> Moves;
        vk::raii::Fence Fence{nullptr};   // 提升到 try 外: 失败回滚时尽力等齐拷贝再销毁中转缓冲
        bool Submitted = false;           // 仅当提交已入队且等待失败时才需要补等(见 catch)
        try {
            // ③ 收集该页存活分配: 放置同尺寸新区间 + 建临时中转缓冲
            for (const auto &Weak : LiveAllocations) {
                auto Alloc = Weak.lock();
                if (!Alloc || Alloc->isReleased() || Alloc->block().get() != RawOld) {
                    continue;
                }
                if (!Alloc->vkBuffer()) {
                    continue;   // attachBuffer 尚未完成的瞬时窗口(见 createBuffer)
                }
                const vk::BufferUsageFlags Usage = Alloc->bufferUsage();
                // 搬移需源为 TransferSrc(读旧内容); 按任务要求 usage 同时含
                // TransferSrc|TransferDst —— 只有单侧位的缓冲内容语义不确定,
                // 保守跳过并计数.
                if (!(Usage & vk::BufferUsageFlagBits::eTransferSrc) ||
                    !(Usage & vk::BufferUsageFlagBits::eTransferDst)) {
                    ++Stats.SkippedCount;
                    continue;
                }
                if (Usage & vk::BufferUsageFlagBits::eShaderDeviceAddress) {
                    ++Stats.SkippedCount;   // 重绑使缓存的 GPU 虚拟地址失效(见论证 2)
                    continue;
                }
                // 中转缓冲: 单一 VkBuffer 同一时刻只能绑定一段内存, 无法以同一
                // 句柄同时读旧写新, 故由中转缓冲先绑定新区间接住拷贝, 拷贝完成
                // 后再把源缓冲重绑到该区间(见 ④⑤).
                vk::raii::Buffer Temp = Device->handle().createBuffer(
                    { {}, Alloc->bufferSize(), vk::BufferUsageFlagBits::eTransferDst, vk::SharingMode::eExclusive });

                // 先占位: 后续任何异常都由回滚路径统一归还已预留区间
                Moves.emplace_back();
                Move &M = Moves.back();
                M.Alloc = Alloc;                       // 保活
                M.Source = Alloc->vkBuffer();
                M.Temp = std::move(Temp);
                const DeviceSizeType MoveAlign =
                    std::max(Alloc->alignment(), M.Temp.getMemoryRequirements().alignment);

                // 放置: 既有空闲区 best-fit(排除源页; 新页/既有页均可用),
                // 放不下则建新页 —— 与 allocate() 同一搜索规则
                std::shared_ptr<VulkanMemoryBlock> DstBlock;
                DeviceSizeType DstOffset = 0, BestWaste = UINT64_MAX;
                for (const auto &Candidate : Pages) {
                    if (Candidate.get() == RawOld || Candidate->memoryTypeIndex() != TypeIndex) {
                        continue;
                    }
                    if (Candidate->size() < DeviceLocalPageSize && !Candidate->isFullyFree()) {
                        continue;
                    }
                    const auto Maybe = Candidate->trySuballocate(Alloc->reservedSize(), MoveAlign);
                    if (!Maybe) {
                        continue;
                    }
                    const DeviceSizeType Waste = Candidate->size() - *Maybe - Alloc->reservedSize();
                    if (Waste < BestWaste) {
                        BestWaste = Waste;
                        DstBlock = Candidate;
                        DstOffset = *Maybe;
                    } else {
                        Candidate->free(*Maybe, Alloc->reservedSize());   // 撤销试分配
                    }
                }
                if (!DstBlock) {
                    const DeviceSizeType BlockSize = std::max(DeviceLocalPageSize, Alloc->reservedSize());
                    DstBlock = std::make_shared<VulkanMemoryBlock>(
                        *Device, BlockSize, TypeIndex,
                        Device->memoryProperties().memoryTypes[TypeIndex].propertyFlags, false);
                    DstOffset = DstBlock->trySuballocate(Alloc->reservedSize(), MoveAlign).value();
                    Pages.push_back(DstBlock);
                }
                M.DstBlock = std::move(DstBlock);
                M.DstOffset = DstOffset;
                M.Temp.bindMemory(M.DstBlock->vkMemory(), M.DstOffset);   // 最后一步(可抛 → 回滚归还区间)
            }
            if (Moves.empty()) {
                continue;   // 本页无可搬移分配(全部被跳过)
            }

            // ④ 录制一次性拷贝命令(临时命令池; 图形队列执行 vkCmdCopyBuffer)
            vk::raii::CommandPool Pool = Device->handle().createCommandPool(
                { vk::CommandPoolCreateFlagBits::eTransient, Device->graphicsFamily() });
            auto Buffers = Device->handle().allocateCommandBuffers(
                { *Pool, vk::CommandBufferLevel::ePrimary, 1 });
            vk::raii::CommandBuffer Cmd = std::move(Buffers.front());
            Cmd.begin({ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
            for (const auto &M : Moves) {
                const std::array<vk::BufferCopy, 1> Regions{ vk::BufferCopy{ 0, 0, M.Alloc->bufferSize() } };
                Cmd.copyBuffer(M.Source, *M.Temp, Regions);
            }
            Cmd.end();

            // ⑤ 提交一次 + 等 fence + 重绑(全程独占图形队列锁). 注意: 嵌套于
            //    VulkanDevice::waitIdle 内 —— 只等本提交的 fence, 不递归调
            //    waitIdle. 队列锁保证"拷贝完成 → 重绑"窗口内提交线程不可能
            //    插入引用旧绑定的新 vkQueueSubmit(见论证 6).
            vk::raii::Fence SubmitFence = Device->handle().createFence({});
            Fence = std::move(SubmitFence);
            Device->graphicsQueue().withExclusiveQueue([&](vk::raii::Queue &Queue) {
                const std::array<vk::CommandBuffer, 1> CommandBuffers{ *Cmd };
                const vk::SubmitInfo Info({}, {}, CommandBuffers, {});
                Queue.submit(vk::ArrayProxy<const vk::SubmitInfo>(Info), *Fence);
                Submitted = true;   // 已入队: 即使随后等待失败, fence 也终会由 GPU(或设备丢失)推进
                if (Device->handle().waitForFences(vk::ArrayProxy<const vk::Fence>(*Fence), VK_TRUE,
                                                   InfiniteTimeout) != vk::Result::eSuccess) {
                    throw std::runtime_error("defragment: 等待拷贝提交完成失败");
                }
                // 本 Vulkan-Hpp 版本已移除依赖 dispatcher 的句柄成员函数
                // (vk::Buffer::bindMemory), 重绑经设备 dispatcher 解析 PFN 调用
                // —— 与 VulkanBuffer 构造中 vkGetBufferDeviceAddress 的既有
                // 习惯一致(raii 动态 dispatcher 下静态 dispatcher 的设备级
                // 函数指针未初始化, 不可走 defaultDispatchLoaderStatic).
                const auto BindFn = Device->handle().getProcAddr("vkBindBufferMemory");
                if (!BindFn) {
                    throw std::runtime_error("defragment: 无法解析 vkBindBufferMemory");
                }
                const auto Bind = reinterpret_cast<PFN_vkBindBufferMemory>(BindFn);
                for (auto &M : Moves) {
                    const VkResult Result = Bind(static_cast<VkDevice>(*Device->handle()),
                                                 static_cast<VkBuffer>(M.Source),
                                                 static_cast<VkDeviceMemory>(M.DstBlock->vkMemory()),
                                                 M.DstOffset);
                    if (Result != VK_SUCCESS) {
                        throw std::runtime_error("defragment: vkBindBufferMemory 重绑失败");
                    }
                    M.Bound = true;
                }
            });

            // ⑥ 提交点: 全部重绑成功 → 记账迁移(旧区间归还旧页, 分配改指新区块)
            for (auto &M : Moves) {
                M.Alloc->retarget(M.DstBlock, M.DstOffset);
                ++Stats.MovedCount;
            }
        } catch (const std::exception &Error) {
            std::fprintf(stderr, "[rhi] defragment: 页处理失败(%s), 回滚本页未提交区间\n", Error.what());
            // 若提交已入队而等待失败(设备丢失等), 尽力再等一次 —— 避免拷贝
            // 仍引用中转缓冲时销毁它(vkDestroyBuffer 期间被设备使用属未定义).
            // 未入队则跳过: fence 永不会置位, 无限等待会挂死引擎.
            // vk::raii::Fence 无 operator bool: 用与 VulkanBuffer::isValid 相同
            // 的判空习惯(解引用取 vk::Fence 再转 bool).
            if (static_cast<bool>(*Fence) && Submitted) {
                try {
                    (void)Device->handle().waitForFences(vk::ArrayProxy<const vk::Fence>(*Fence), VK_TRUE,
                                                         InfiniteTimeout);
                } catch (...) {
                    // 设备可能已丢失: 吞掉, 回滚照常(丢失路径由引擎重建处理)
                }
            }
            for (auto &M : Moves) {
                if (M.Bound) {
                    // 已重绑者必须同步记账, 保持分配与绑定一致
                    M.Alloc->retarget(M.DstBlock, M.DstOffset);
                    ++Stats.MovedCount;
                } else if (M.DstBlock) {
                    // 未消费的新区间归还(源缓冲从未重绑, 旧绑定原样有效)
                    M.DstBlock->free(M.DstOffset, M.Alloc->reservedSize());
                    ++Stats.SkippedCount;
                }
            }
        }
        Moves.clear();   // 释放分配保活引用与中转缓冲(含旧页引用)

        // ⑦ 旧页若已完全空闲 → 整页释放. 与 releaseCachedPages 同一判定:
        //    仅剩分配器自身引用时移除(尊重延迟析构语义, 不绕过既有路径).
        const bool FullyFree = RawOld->isFullyFree();
        const DeviceSizeType OldSize = RawOld->size();
        Page.reset();   // 释放候选快照引用, 使 use_count 判定与 releaseCachedPages 等价
        if (FullyFree) {
            for (auto It = Pages.begin(); It != Pages.end(); ++It) {
                if (It->get() == RawOld && It->use_count() == 1) {
                    Stats.FreedBytes += OldSize;
                    Pages.erase(It);
                    break;
                }
            }
        }
        // 建而未用/回滚遗留的完全空闲页一并回收(走既有判定)
        purgeFullyFreePagesLocked();
    }

    // 出口重算统计(反映本次整理后的真实碎片量)
    uint64_t Remaining = 0;
    for (const auto &Page : Pages) {
        if (!Page->isHostVisible() && !Page->isFullyFree()) {
            Remaining += Page->freeBytes();
        }
    }
    FragmentedDeviceLocalBytes.store(Remaining, std::memory_order_relaxed);
    if (Stats.MovedCount > 0 || Stats.FreedBytes > 0) {
        std::fprintf(stderr, "[rhi] defragment: 搬移 %zu 个分配, 整页释放 %llu 字节, 跳过 %zu\n",
                     Stats.MovedCount, static_cast<unsigned long long>(Stats.FreedBytes), Stats.SkippedCount);
    }
    return Stats;
}

} // namespace pictor::rhi
