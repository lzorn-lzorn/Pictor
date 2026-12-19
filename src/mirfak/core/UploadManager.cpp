// UploadManager.cpp — 帧槽位环状 staging 上传器实现
// ============================================================================
//
// 资源生命周期"帧内"层: 每槽位一段 CPUToGPU staging 缓冲, beginFrame 重置
// 游标, stage() 线性分配对齐区间, copy* 录制 staging → GPU 拷贝。槽位 fence
// 退休(RhiSystem 保证)后该槽位内存可安全覆写; 容量不足时分配新缓冲, 旧
// 缓冲以 shared_ptr 引用计数交还设备。
//
// 设备来源: 构造后经 bindDevice() 绑定(实时路径由 RenderBackend 完成);
// 未绑定时 stage() 安全 no-op(返回空 Buffer 区间, 调用方按空跳过)。
//
// 线程契约: beginFrame / stage / copy* 同线程(录制线程)。

#include <mirfak/core/UploadManager.hpp>

#include <infra/logger/Logger.hpp>

#include <algorithm>
#include <cassert>
#include <cstring>

namespace pictor::mirfak {

DECLARE_LOG_CATEGORY(LogUploadManager, "#16A085");

UploadManager::UploadManager(uint32_t InFrameSlots)
    : FrameSlots(std::max(1u, InFrameSlots))
{
    Slots.resize(FrameSlots);
}

UploadManager::~UploadManager()
{
    clear();
}

void UploadManager::beginFrame(uint32_t SlotIndex)
{
    assert(SlotIndex < Slots.size() && "UploadManager: 槽位越界");
    if (SlotIndex >= Slots.size()) {
        return;   // 越界忽略(断言仅调试期)
    }
    // 槽位 fence 已退休(RhiSystem 保证), 重置游标即可安全覆写。
    ActiveSlot = SlotIndex;
    Slots[SlotIndex].Cursor = 0;
}

UploadManager::UploadRegion UploadManager::stage(std::span<std::byte const> Data, uint64_t Alignment)
{
    Slot& S = Slots[ActiveSlot];

    if (Alignment == 0) {
        Alignment = 1;
    }
    uint64_t const AlignedSize = (Data.size() + Alignment - 1) / Alignment * Alignment;

    ensureCapacity(S, AlignedSize);

    // 对齐游标后写入(返回区间 Offset = 对齐后游标, Size = 原始字节数)。
    S.Cursor = (S.Cursor + Alignment - 1) / Alignment * Alignment;
    if (!Data.empty() && S.Mapped != nullptr) {
        std::memcpy(S.Mapped + S.Cursor, Data.data(), Data.size());
    }

    UploadRegion Region{S.Buffer, S.Cursor, Data.size()};
    S.Cursor += AlignedSize;   // 按对齐后尺寸推进, 保证下一段不重叠
    return Region;
}

void UploadManager::ensureCapacity(Slot& In, uint64_t Required) noexcept
{
    if (In.Buffer && In.Capacity >= Required) {
        return;
    }
    if (!BoundDevice) {
        return;   // 设备未绑定: 保持空, 调用方按空跳过
    }
    rhi::RDevice* Device = BoundDevice;
    try {
        // 容量策略: max(旧容量×2, 需要 + 16MB 余量)。
        uint64_t const NewCapacity = std::max<uint64_t>(In.Capacity * 2, Required + 16ull * 1024ull * 1024ull);

        rhi::BufferDescriptor Desc;
        Desc.Size = NewCapacity;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
        Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName = "upload_staging";
        auto NewBuffer = Device->createBuffer(Desc);
        if (!NewBuffer) {
            LOG_ERROR(LogUploadManager, "staging 缓冲创建失败({} 字节)", NewCapacity);
            return;
        }
        void* Ptr = NewBuffer->map(0, NewCapacity);

        // 旧缓冲 reset: 设备存活期间安全(其引用由在途帧的槽位 fence 保证)。
        In.Buffer = std::move(NewBuffer);
        In.Mapped = static_cast<uint8_t*>(Ptr);
        In.Capacity = NewCapacity;
    } catch (std::exception const& E) {
        LOG_ERROR(LogUploadManager, "staging 扩容异常: {}", E.what());
    }
}

void UploadManager::copyToBuffer(rhi::RCommandList& CommandList, UploadRegion const& Region,
                                 std::shared_ptr<rhi::RBuffer> const& Dst, uint64_t DstOffset) const
{
    if (!Region.Buffer || !Dst || Region.Size == 0) {
        return;
    }
    rhi::BufferCopyRegion Copy;
    Copy.SourceOffset = Region.Offset;
    Copy.DestinationOffset = DstOffset;
    Copy.Size = Region.Size;
    std::array<rhi::BufferCopyRegion, 1> const Regions{Copy};
    CommandList.copyBuffer(Region.Buffer, Dst, Regions);
}

void UploadManager::copyToImage(rhi::RCommandList& CommandList, UploadRegion const& Region,
                                std::shared_ptr<rhi::RImage> const& Dst,
                                uint32_t Width, uint32_t Height,
                                uint32_t MipLevel, uint32_t BaseLayer) const
{
    if (!Region.Buffer || !Dst || Region.Size == 0) {
        return;
    }
    rhi::BufferImageCopyRegion Copy;
    Copy.BufferOffset = Region.Offset;
    Copy.BufferRowLength = 0;      // 0 = 紧密行
    Copy.BufferImageHeight = 0;    // 0 = 紧密排列
    Copy.Image = rhi::ImageSubresourceRange{
        rhi::EImageAspect::Color, MipLevel, 1, BaseLayer, 1};
    Copy.ImageOffset = rhi::ImageOffset3D{0, 0, 0};
    Copy.ImageExtent = rhi::ImageExtent3D{Width, Height, 1};
    std::array<rhi::BufferImageCopyRegion, 1> const Regions{Copy};
    CommandList.copyBufferToImage(Region.Buffer, Dst, Regions);
}

void UploadManager::clear() noexcept
{
    for (Slot& S : Slots) {
        S.Buffer.reset();
        S.Mapped = nullptr;
        S.Capacity = 0;
        S.Cursor = 0;
    }
    BoundDevice = nullptr;
}

} // namespace pictor::mirfak
