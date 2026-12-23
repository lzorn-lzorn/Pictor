// VulkanDevice.cpp — 设备构造 / 资源创建 / 内存 / 延迟释放 / renderpass 缓存.

#include "VulkanDevice.hpp"
#include "VulkanCommandList.hpp"
#include "VulkanSwapchain.hpp"
#include "VulkanTransientHeap.hpp"
#include "VulkanPipeline.hpp"
#include "VulkanBindGroup.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {

[[nodiscard]] vk::MemoryPropertyFlags bufferRequiredProperties(EMemoryUsage Usage, const BufferDescriptor &Desc) {
    switch (Usage) {
        case EMemoryUsage::GPUOnly:
            return vk::MemoryPropertyFlagBits::eDeviceLocal;
        case EMemoryUsage::CPUToGPU:
            return vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
        case EMemoryUsage::GPUToCPU:
        case EMemoryUsage::CPUOnly:
            return vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent |
                   vk::MemoryPropertyFlagBits::eHostCached;
        case EMemoryUsage::Auto:
        default:
            if (Desc.PersistentlyMapped) {
                return vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
            }
            return vk::MemoryPropertyFlagBits::eDeviceLocal;
    }
}

[[nodiscard]] VulkanImageView *vkView(const std::shared_ptr<RImageView> &V) {
    return static_cast<VulkanImageView *>(V.get());
}

[[nodiscard]] VulkanImage *vkImg(const std::shared_ptr<RImage> &I) {
    return static_cast<VulkanImage *>(I.get());
}

[[nodiscard]] vk::Format effectiveViewFormat(const VulkanImageView *V) noexcept {
    if (V->getDescriptor().Format != EFormat::Undefined) {
        return toVkFormat(V->getDescriptor().Format);
    }
    return toVkFormat(vkImg(V->getImage())->getDescriptor().Format);
}

} // namespace

// ===========================================================================
// getDevice 出线定义(依赖 VulkanDevice 完整类型, 见头文件)
// ===========================================================================

RDevice &VulkanBuffer::getDevice() const noexcept { return *Device; }
RDevice &VulkanImage::getDevice() const noexcept { return *Device; }
RDevice &VulkanImageView::getDevice() const noexcept { return *Device; }
RDevice &VulkanSampler::getDevice() const noexcept { return *Device; }
RDevice &VulkanShader::getDevice() const noexcept { return *Device; }
RDevice &VulkanTexture::getDevice() const noexcept { return *Device; }
RDevice &VulkanBindGroupLayout::getDevice() const noexcept { return *Device; }
RDevice &VulkanBindGroup::getDevice() const noexcept { return *Device; }
RDevice &VulkanPipelineLayout::getDevice() const noexcept { return *Device; }
RDevice &VulkanPipelineCache::getDevice() const noexcept { return *Device; }
RDevice &VulkanPipeline::getDevice() const noexcept { return *Device; }
RDevice &VulkanRenderPass::getDevice() const noexcept { return *Device; }
RDevice &VulkanFramebuffer::getDevice() const noexcept { return *Device; }
RDevice &VulkanAccelerationStructure::getDevice() const noexcept { return *Device; }

// ===========================================================================
// 设备生命周期
// ===========================================================================

VulkanDevice::VulkanDevice(VulkanContextPtr InContext, uint32_t InAdapterIndex, AdapterInfo InAdapter)
    : Context(std::move(InContext)), AdapterIndex(InAdapterIndex), Adapter(std::move(InAdapter)) {
    const uint32_t Graphics = Context->GraphicsQueueFamilyIndex;
    const uint32_t Compute = Context->ComputeQueueFamilyIndex;
    const uint32_t Transfer = Context->CopyQueueFamilyIndex;
    const uint32_t Present = Context->PresentQueueFamilyIndex;

    GraphicsQueue = std::make_shared<VulkanQueue>(this, ECommandQueueType::Graphics, Graphics);
    ComputeQueue = std::make_shared<VulkanQueue>(this, ECommandQueueType::Compute, Compute);
    TransferQueue = std::make_shared<VulkanQueue>(this, ECommandQueueType::Copy, Transfer);
    PresentQueue = std::make_shared<VulkanQueue>(this, ECommandQueueType::Graphics, Present);

    AllQueueFamilies = { Graphics, Compute, Transfer, Present };
    std::sort(AllQueueFamilies.begin(), AllQueueFamilies.end());
    AllQueueFamilies.erase(std::unique(AllQueueFamilies.begin(), AllQueueFamilies.end()), AllQueueFamilies.end());

    MemoryProps = Context->PhysicalDevices[AdapterIndex].getMemoryProperties();
    Features = Context->EnabledFeatures;
    Capabilities = Context->EnabledCapabilities;
    NativeHandle = toVoidHandle(static_cast<VkDevice>(*Context->Device));
    populateLimits();
    // 评审修复: 光追管线属性(SBT 句柄尺寸/基对齐)在能力启用时按设备实际
    // 查询 —— traceRays 不得硬编码 32B 句柄(AMD 为 16B, 错位读越界)。
    if (Capabilities.RayTracing) {
        auto Chain = Context->PhysicalDevices[AdapterIndex]
                         .getProperties2<vk::PhysicalDeviceProperties2,
                                         vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
        RtProps = Chain.template get<vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
    }

    MemoryAllocator = std::make_unique<VulkanMemoryAllocator>(*this);
    DescriptorAllocator = std::make_unique<VulkanDescriptorAllocator>(*this);

    // 调试命名(VK_EXT_debug_utils 已启用时)
    const auto Fn = Context->Device.getProcAddr("vkSetDebugUtilsObjectNameEXT");
    if (Fn) {
        SetDebugUtilsObjectNameFn = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(Fn);
        DebugUtilsSupported = true;
    }
}

VulkanDevice::~VulkanDevice() {
    // 析构契约: 资源应已全部释放; 兜底清空延迟释放与子分配页
    drainDeferredReleases();
    MemoryAllocator.reset();
    DescriptorAllocator.reset();
    RenderPassCache.clear();
    GraphicsQueue.reset();
    ComputeQueue.reset();
    TransferQueue.reset();
    PresentQueue.reset();
}

void VulkanDevice::requireReady() const {
    if (Context->isDeviceLost()) {
        throw std::runtime_error("VulkanDevice: 设备已丢失, 需重建 RHI/设备与全部资源");
    }
}

void VulkanDevice::populateLimits() {
    const auto &L = Context->PhysicalDevices[AdapterIndex].getProperties().limits;
    Limits.MaxImageDimension2D = L.maxImageDimension2D;
    Limits.MaxImageArrayLayers = L.maxImageArrayLayers;
    Limits.MaxColorAttachments = L.maxColorAttachments;
    Limits.MaxFramebufferWidth = L.maxFramebufferWidth;
    Limits.MaxFramebufferHeight = L.maxFramebufferHeight;
    Limits.MaxViewports = L.maxViewports;
    Limits.MaxPushConstantsSize = L.maxPushConstantsSize;
    Limits.MaxBoundDescriptorSets = L.maxBoundDescriptorSets;
    Limits.MaxPerStageDescriptorSamplers = L.maxPerStageDescriptorSamplers;
    Limits.MaxPerStageDescriptorUniformBuffers = L.maxPerStageDescriptorUniformBuffers;
    Limits.MaxPerStageDescriptorStorageBuffers = L.maxPerStageDescriptorStorageBuffers;
    Limits.MaxPerStageDescriptorSampledImages = L.maxPerStageDescriptorSampledImages;
    Limits.MaxPerStageDescriptorStorageImages = L.maxPerStageDescriptorStorageImages;
    Limits.MaxDescriptorSetUniformBuffers = L.maxDescriptorSetUniformBuffers;
    Limits.MaxDescriptorSetStorageBuffers = L.maxDescriptorSetStorageBuffers;
    Limits.MaxSamplerAnisotropy = L.maxSamplerAnisotropy;
    Limits.MaxSamplerLodBias = L.maxSamplerLodBias;
    Limits.MaxComputeWorkGroupCountX = L.maxComputeWorkGroupCount[0];
    Limits.MaxComputeWorkGroupCountY = L.maxComputeWorkGroupCount[1];
    Limits.MaxComputeWorkGroupCountZ = L.maxComputeWorkGroupCount[2];
    Limits.MaxComputeWorkGroupSizeX = L.maxComputeWorkGroupSize[0];
    Limits.MaxComputeWorkGroupSizeY = L.maxComputeWorkGroupSize[1];
    Limits.MaxComputeWorkGroupSizeZ = L.maxComputeWorkGroupSize[2];
    Limits.MaxComputeWorkGroupInvocations = L.maxComputeWorkGroupInvocations;
    Limits.MaxSampleMaskWords = L.maxSampleMaskWords;
    Limits.MinUniformBufferOffsetAlignment = L.minUniformBufferOffsetAlignment;
    Limits.MinStorageBufferOffsetAlignment = L.minStorageBufferOffsetAlignment;
    Limits.MinMemoryMapAlignment = L.minMemoryMapAlignment;
    Limits.NonCoherentAtomSize = L.nonCoherentAtomSize;
    Limits.OptimalBufferCopyOffsetAlignment = L.optimalBufferCopyOffsetAlignment;
    Limits.OptimalBufferCopyRowPitchAlignment = L.optimalBufferCopyRowPitchAlignment;
    // 时间戳有效位数以【图形队列族】为准(查询池在该队列上使用; MoltenVK 等
    // 实现设备级 limits.timestampValidBits 非零但图形队列族可为 0 —— 此时
    // writeTimestamp 违反校验且结果无效, 上层据此禁用时间戳路径)。
    uint32_t TimestampBits = 0;
    try {
        uint32_t const Family = Context->familyIndex(ECommandQueueType::Graphics);
        auto const& Families = Context->PhysicalDevices[AdapterIndex].getQueueFamilyProperties();
        if (Family < Families.size()) {
            TimestampBits = Families[Family].timestampValidBits;
        }
    } catch (...) {
        TimestampBits = 0;
    }
    Limits.TimestampValidBits = std::min<uint32_t>(TimestampBits, 64);
    Limits.TimestampPeriodNanoseconds = static_cast<double>(L.timestampPeriod);
}

EDeviceStatus VulkanDevice::getStatus() const noexcept {
    return Context->DeviceStatus.load(std::memory_order_relaxed);
}

uint32_t VulkanDevice::queueFamily(ECommandQueueType Type) const noexcept {
    return Context->familyIndex(Type);
}

uint32_t VulkanDevice::findMemoryType(uint32_t TypeBits, vk::MemoryPropertyFlags Required,
                                      vk::MemoryPropertyFlags Preferred) const {
    uint32_t Best = UINT32_MAX;
    int BestScore = -1;
    for (uint32_t I = 0; I < MemoryProps.memoryTypeCount; ++I) {
        if (!(TypeBits & (1u << I))) {
            continue;
        }
        const auto Flags = MemoryProps.memoryTypes[I].propertyFlags;
        if ((Flags & Required) != Required) {
            continue;
        }
        // 偏好评分: 命中偏好位越多分越高
        int Score = 0;
        if (Preferred) {
            Score = std::popcount(static_cast<uint32_t>(Flags & Preferred));
        }
        if (Score > BestScore) {
            BestScore = Score;
            Best = I;
        }
    }
    if (Best == UINT32_MAX) {
        throw std::runtime_error("VulkanDevice: 找不到满足要求的内存类型");
    }
    return Best;
}

// ===========================================================================
// 缓冲
// ===========================================================================

VulkanBuffer::VulkanBuffer(VulkanDevice *InDevice, const BufferDescriptor &InDesc,
                           vk::raii::Buffer &&InHandle, std::shared_ptr<VulkanMemoryAllocation> InMemory)
    : Device(InDevice), Desc(InDesc), Handle(std::move(InHandle)), Memory(std::move(InMemory)) {
    NativeHandle = toVoidHandle(static_cast<VkBuffer>(*Handle));
    if (Desc.Usage.hasAny(EBufferUsage_t::DeviceAddress)) {
        const auto Fn = Device->handle().getProcAddr("vkGetBufferDeviceAddress");
        if (Fn) {
            auto GetFn = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(Fn);
            VkBufferDeviceAddressInfo Info{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr,
                                            static_cast<VkBuffer>(*Handle) };
            DeviceAddress = GetFn(static_cast<VkDevice>(*Device->handle()), &Info);
        }
    }
    if (!Desc.DebugName.empty()) {
        Device->setDebugName(VK_OBJECT_TYPE_BUFFER, static_cast<VkBuffer>(*Handle), Desc.DebugName);
    }
}

VulkanBuffer::VulkanBuffer(VulkanDevice *InDevice, const BufferDescriptor &InDesc,
                           vk::raii::Buffer &&InHandle, const std::shared_ptr<RTransientHeap> &InHeap,
                           DeviceSizeType InOffset, DeviceSizeType InSize)
    : Device(InDevice), Desc(InDesc), Handle(std::move(InHandle)),
      PlacedHeap(std::static_pointer_cast<VulkanTransientHeap>(InHeap)),
      PlacedOffset(InOffset), PlacedSize(InSize) {
    NativeHandle = toVoidHandle(static_cast<VkBuffer>(*Handle));
}

VulkanBuffer::~VulkanBuffer() = default;

void *VulkanBuffer::map(DeviceSizeType Offset, DeviceSizeType Size) {
    if (Memory) {
        return Memory->map(Offset, Size);
    }
    if (PlacedHeap) {
        throw std::logic_error("VulkanBuffer::map: placed 缓冲不可主机映射");
    }
    return nullptr;
}

void VulkanBuffer::unmap() {
    if (Memory) {
        Memory->unmap();
    }
}

void VulkanBuffer::flush(DeviceSizeType Offset, DeviceSizeType Size) {
    if (Memory) {
        Memory->flush(Offset, Size);
    }
}

void VulkanBuffer::invalidate(DeviceSizeType Offset, DeviceSizeType Size) {
    if (Memory) {
        Memory->invalidate(Offset, Size);
    }
}

std::shared_ptr<RBuffer> VulkanDevice::createBuffer(const BufferDescriptor &Desc) {
    requireReady();
    if (Desc.Size == 0) {
        throw std::runtime_error("createBuffer: Size 不能为 0");
    }
    vk::BufferUsageFlags Usage = toVkBufferUsage(Desc.Usage);
    if (!Usage) {
        Usage = vk::BufferUsageFlagBits::eTransferDst;
    }
    vk::BufferCreateInfo Info({}, Desc.Size, Usage, vk::SharingMode::eExclusive);
    vk::raii::Buffer Buffer = handle().createBuffer(Info);
    const auto Reqs = Buffer.getMemoryRequirements();

    const vk::MemoryPropertyFlags Required = bufferRequiredProperties(Desc.MemoryUsage, Desc);
    vk::MemoryPropertyFlags Preferred{};
    if (Desc.MemoryUsage == EMemoryUsage::GPUToCPU) {
        Preferred = vk::MemoryPropertyFlagBits::eHostCached;
    }
    const uint32_t TypeIndex = findMemoryType(Reqs.memoryTypeBits, Required, Preferred);
    const auto Properties = MemoryProps.memoryTypes[TypeIndex].propertyFlags;
    auto Memory = MemoryAllocator->allocate(TypeIndex, Reqs.size, Reqs.alignment, Properties,
                                            Limits.NonCoherentAtomSize, false);
    Buffer.bindMemory(Memory->vkMemory(), Memory->offset());
    // defrag 登记(仅 createBuffer 子分配路径; placed 缓冲不经分配器, 无本对象):
    // 记录 VkBuffer 句柄/用途位/实际大小, 供 defrag 搬移时拷贝与重绑判定.
    Memory->attachBuffer(*Buffer, Usage, Desc.Size);
    return std::make_shared<VulkanBuffer>(this, Desc, std::move(Buffer), std::move(Memory));
}

std::shared_ptr<RBuffer> VulkanDevice::createPlacedBuffer(const BufferDescriptor &Desc,
                                                          const std::shared_ptr<RTransientHeap> &Heap,
                                                          DeviceSizeType Offset) {
    requireReady();
    auto *VkHeap = static_cast<VulkanTransientHeap *>(Heap.get());
    if (!VkHeap) {
        throw std::invalid_argument("createPlacedBuffer: 堆不属于本后端");
    }
    vk::BufferUsageFlags Usage = toVkBufferUsage(Desc.Usage);
    if (!Usage) {
        Usage = vk::BufferUsageFlagBits::eTransferDst;
    }
    vk::BufferCreateInfo Info({}, Desc.Size, Usage, vk::SharingMode::eExclusive);
    vk::raii::Buffer Buffer = handle().createBuffer(Info);
    const auto Reqs = Buffer.getMemoryRequirements();
    if ((Reqs.memoryTypeBits & (1u << VkHeap->memoryTypeIndex())) == 0) {
        throw std::invalid_argument("createPlacedBuffer: 堆内存类型与缓冲需求不兼容");
    }
    if (Offset % Reqs.alignment != 0 || Offset + Desc.Size > VkHeap->getSize()) {
        throw std::out_of_range("createPlacedBuffer: 偏移未对齐或越界");
    }
    Buffer.bindMemory(VkHeap->vkMemory(), Offset);
    return std::make_shared<VulkanBuffer>(this, Desc, std::move(Buffer), Heap, Offset, Desc.Size);
}

std::optional<MemoryRequirements> VulkanDevice::getBufferMemoryRequirements(const BufferDescriptor &Desc) {
    if (Desc.Size == 0) {
        return std::nullopt;
    }
    vk::BufferUsageFlags Usage = toVkBufferUsage(Desc.Usage);
    if (!Usage) {
        Usage = vk::BufferUsageFlagBits::eTransferDst;
    }
    vk::raii::Buffer Buffer = handle().createBuffer({ {}, Desc.Size, Usage, vk::SharingMode::eExclusive });
    const auto Reqs = Buffer.getMemoryRequirements();
    return MemoryRequirements{ Reqs.size, Reqs.alignment, Reqs.memoryTypeBits };
}

// ===========================================================================
// 图像
// ===========================================================================

VulkanImage::VulkanImage(VulkanDevice *InDevice, const ImageDescriptor &InDesc, bool EnableAliasing, bool BindMemory)
    : Device(InDevice), Desc(InDesc) {
    vk::Format Format = toVkFormat(Desc.Format);
    if (Format == vk::Format::eUndefined) {
        throw std::runtime_error("createImage: 不支持的格式");
    }
    vk::ImageUsageFlags Usage = toVkImageUsage(Desc.Usage);
    if (!Usage) {
        throw std::runtime_error("createImage: 至少需要一个用途位");
    }
    vk::ImageCreateFlags Flags{};
    if (isCubeDimension(Desc.Dimension)) {
        Flags |= vk::ImageCreateFlagBits::eCubeCompatible;
    }
    if (EnableAliasing) {
        Flags |= vk::ImageCreateFlagBits::eAlias;
    }
    // 评审修复: 视图格式重解释(createImageView 允许格式覆盖)要求图像带
    // VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, 此前从不置位 → 覆盖格式的视图
    // 触发 VUID-vkCreateImageView-format-01762。恒置位安全(仅为视图格式
    // 兼容声明, 不改变图像格式)。
    Flags |= vk::ImageCreateFlagBits::eMutableFormat;
    uint32_t Layers = Desc.ArrayLayers;
    if (Desc.Dimension == EImageDimension::Cube) {
        Layers = 6;
    } else if (Desc.Dimension == EImageDimension::CubeArray) {
        Layers = Desc.ArrayLayers * 6;
    }
    vk::ImageCreateInfo Info(Flags, toVkImageType(Desc.Dimension), Format,
                             vk::Extent3D{ Desc.Width, Desc.Height, Desc.Depth },
                             Desc.MipLevels, Layers, toVkSampleCount(Desc.Samples),
                             toVkImageTiling(Desc.Tiling), Usage, vk::SharingMode::eExclusive,
                             {}, vk::ImageLayout::eUndefined);
    Owned = Device->handle().createImage(Info);
    Raw = static_cast<VkImage>(static_cast<vk::Image>(*Owned));
    NativeHandle = toVoidHandle(Raw);
    if (BindMemory) {
        const auto Reqs = Owned->getMemoryRequirements();
        const uint32_t TypeIndex = Device->findMemoryType(Reqs.memoryTypeBits, {},
                                                          vk::MemoryPropertyFlagBits::eDeviceLocal);
        Dedicated = Device->handle().allocateMemory({ Reqs.size, TypeIndex });
        Owned->bindMemory(*Dedicated, 0);
    }
    if (!Desc.DebugName.empty()) {
        Device->setDebugName(VK_OBJECT_TYPE_IMAGE, static_cast<VkImage>(Raw), Desc.DebugName);
    }
}

std::shared_ptr<VulkanImage> VulkanImage::create(VulkanDevice *Device, const ImageDescriptor &Desc) {
    return std::make_shared<VulkanImage>(Device, Desc, false, true);
}

std::shared_ptr<VulkanImage> VulkanImage::createUnbound(VulkanDevice *Device, const ImageDescriptor &Desc,
                                                        bool EnableAliasing) {
    return std::make_shared<VulkanImage>(Device, Desc, EnableAliasing, false);
}

std::shared_ptr<VulkanImage> VulkanImage::wrapExternal(VulkanDevice *Device, const ImageDescriptor &Desc, VkImage Image) {
    auto Result = std::make_shared<VulkanImage>(Device, Desc, false, false);
    Result->Owned.reset();          // 外部图像无所有权
    Result->Raw = Image;
    Result->External = true;
    Result->NativeHandle = toVoidHandle(Image);
    return Result;
}

VulkanImage::~VulkanImage() = default;

void VulkanImage::bindPlacedMemory(const std::shared_ptr<RTransientHeap> &Heap, DeviceSizeType Offset) {
    if (isMemoryBound()) {
        throw std::logic_error("VulkanImage::bindPlacedMemory: 图像已绑定显存");
    }
    auto *VkHeap = static_cast<VulkanTransientHeap *>(Heap.get());
    const auto Reqs = Owned->getMemoryRequirements();
    if ((Reqs.memoryTypeBits & (1u << VkHeap->memoryTypeIndex())) == 0) {
        throw std::invalid_argument("bindPlacedMemory: 堆内存类型与图像需求不兼容");
    }
    if (Offset % Reqs.alignment != 0) {
        throw std::out_of_range("bindPlacedMemory: 偏移未对齐");
    }
    Owned->bindMemory(VkHeap->vkMemory(), Offset);
    PlacedHeap = std::static_pointer_cast<VulkanTransientHeap>(Heap);
    PlacedOffset = Offset;
    PlacedSize = Reqs.size;
}

MemoryRequirements VulkanImage::getMemoryRequirements() const {
    const auto Reqs = Owned ? Owned->getMemoryRequirements() : vk::MemoryRequirements{};
    return MemoryRequirements{ Reqs.size, Reqs.alignment, Reqs.memoryTypeBits };
}

std::shared_ptr<RImage> VulkanDevice::createImage(const ImageDescriptor &Desc) {
    requireReady();
    return VulkanImage::create(this, Desc);
}

std::shared_ptr<RImage> VulkanDevice::createPlacedImage(const ImageDescriptor &Desc,
                                                        const std::shared_ptr<RTransientHeap> &Heap,
                                                        DeviceSizeType Offset) {
    requireReady();
    auto Image = VulkanImage::createUnbound(this, Desc, true);   // 别名资源必须 ALIAS_BIT
    Image->bindPlacedMemory(Heap, Offset);
    return Image;
}

std::optional<MemoryRequirements> VulkanDevice::getImageMemoryRequirements(const ImageDescriptor &Desc) {
    try {
        auto Image = VulkanImage::createUnbound(this, Desc, false);
        return Image->getMemoryRequirements();
    } catch (...) {
        return std::nullopt;
    }
}

// ===========================================================================
// 视图 / 采样器 / 着色器 / 纹理
// ===========================================================================

VulkanImageView::VulkanImageView(VulkanDevice *InDevice, const ImageViewDescriptor &InDesc,
                                 vk::raii::ImageView &&InHandle)
    : Device(InDevice), Desc(InDesc), Image(InDesc.Image), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkImageView>(*Handle));
}

std::shared_ptr<RImageView> VulkanDevice::createImageView(const ImageViewDescriptor &Desc) {
    requireReady();
    if (!Desc.Image) {
        throw std::runtime_error("createImageView: 缺少图像");
    }
    auto *Image = vkImg(Desc.Image);
    vk::Format Format = Desc.Format != EFormat::Undefined ? toVkFormat(Desc.Format)
                                                          : toVkFormat(Image->getDescriptor().Format);
    if (Format == vk::Format::eUndefined) {
        throw std::runtime_error("createImageView: 不支持的格式");
    }
    vk::ImageViewCreateInfo Info({}, Image->vkImage(), toVkImageViewType(Desc.Dimension), Format, {},
                                 vk::ImageSubresourceRange{ toVkImageAspect(Desc.Aspect), Desc.BaseMip,
                                                            Desc.MipCount, Desc.BaseLayer, Desc.LayerCount });
    vk::raii::ImageView View = handle().createImageView(Info);
    return std::make_shared<VulkanImageView>(this, Desc, std::move(View));
}

VulkanSampler::VulkanSampler(VulkanDevice *InDevice, const SamplerDescriptor &InDesc, vk::raii::Sampler &&InHandle)
    : Device(InDevice), Desc(InDesc), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkSampler>(*Handle));
}

std::shared_ptr<RSampler> VulkanDevice::createSampler(const SamplerDescriptor &Desc) {
    requireReady();
    float MaxAnisotropy = Desc.MaxAnisotropy;
    if (MaxAnisotropy > 1.0f) {
        if (!Features.SamplerAnisotropy) {
            MaxAnisotropy = 1.0f;
        } else {
            MaxAnisotropy = std::min(MaxAnisotropy, Limits.MaxSamplerAnisotropy);
        }
    }
    vk::SamplerCreateInfo Info({},
                               toVkFilter(Desc.MinFilter), toVkFilter(Desc.MagFilter), toVkMipmapMode(Desc.MipFilter),
                               toVkAddressMode(Desc.AddressU), toVkAddressMode(Desc.AddressV), toVkAddressMode(Desc.AddressW),
                               Desc.MipLodBias, MaxAnisotropy > 1.0f, MaxAnisotropy,
                               Desc.CompareEnable, toVkCompareOp(Desc.CompareOp),
                               Desc.MinLod, Desc.MaxLod, toVkBorderColor(Desc.BorderColor), false);
    return std::make_shared<VulkanSampler>(this, Desc, handle().createSampler(Info));
}

VulkanShader::VulkanShader(VulkanDevice *InDevice, const ShaderDescriptor &InDesc, vk::raii::ShaderModule &&InHandle)
    : Device(InDevice), Stage(InDesc.Stage), ContentHash(InDesc.ContentHash),
      EntryPoint(InDesc.EntryPoint), DebugName(InDesc.DebugName), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkShaderModule>(*Handle));
}

std::shared_ptr<RShader> VulkanDevice::createShader(const ShaderDescriptor &Desc) {
    requireReady();
    if (Desc.Binary.Format != EShaderBinaryFormat::SPIRV) {
        throw std::runtime_error("createShader: Vulkan 后端只接受 SPIR-V 二进制");
    }
    if (Desc.Binary.Data.empty() || Desc.Binary.Data.size() % 4 != 0) {
        throw std::runtime_error("createShader: SPIR-V 数据为空或长度未按 4 字节对齐");
    }
    vk::ShaderModuleCreateInfo Info({}, Desc.Binary.Data.size(),
                                    reinterpret_cast<const uint32_t *>(Desc.Binary.Data.data()));
    return std::make_shared<VulkanShader>(this, Desc, handle().createShaderModule(Info));
}

VulkanTexture::VulkanTexture(VulkanDevice *InDevice, std::shared_ptr<RImage> InImage,
                             std::shared_ptr<RImageView> InView, std::shared_ptr<RSampler> InSampler)
    : Device(InDevice), Image(std::move(InImage)), View(std::move(InView)), Sampler(std::move(InSampler)) {
}

std::shared_ptr<RTexture> VulkanDevice::createTexture(const TextureDescriptor &Desc) {
    auto Image = createImage(Desc.Image);
    ImageViewDescriptor ViewDesc{};
    ViewDesc.Image = Image;
    ViewDesc.Dimension = Desc.Image.Dimension;
    ViewDesc.Aspect = isDepthFormat(Desc.Image.Format) ? EImageAspect::Depth : EImageAspect::Color;
    auto View = createImageView(ViewDesc);
    auto Sampler = createSampler(Desc.Sampler);
    return std::make_shared<VulkanTexture>(this, std::move(Image), std::move(View), std::move(Sampler));
}

// ===========================================================================
// 同步对象
// ===========================================================================

std::shared_ptr<RFence> VulkanDevice::createFence(bool Signaled) {
    requireReady();
    return std::make_shared<VulkanFence>(this, Signaled);
}

std::shared_ptr<RSemaphore> VulkanDevice::createSemaphore() {
    requireReady();
    return std::make_shared<VulkanSemaphore>(this, false, 0);
}

std::shared_ptr<RSemaphore> VulkanDevice::createTimelineSemaphore(uint64_t InitialValue) {
    requireReady();
    if (!Capabilities.TimelineSemaphores) {
        return {};
    }
    return std::make_shared<VulkanSemaphore>(this, true, InitialValue);
}

std::shared_ptr<REvent> VulkanDevice::createEvent() {
    requireReady();
    return std::make_shared<VulkanEvent>(this);
}

bool VulkanDevice::deferRelease(std::shared_ptr<void> Resource, const std::shared_ptr<RFence> &Fence) {
    if (!Resource) {
        return false;
    }
    // 评审修复: 空 fence 的条目在 collectDeferredReleases 会被立即判定
    // Ready → 在途资源提前销毁(use-after-free)。延迟释放必须携带完成原语。
    if (!Fence) {
        std::fprintf(stderr, "[vulkan] deferRelease: 拒绝空 fence(在途资源提前销毁风险)\n");
        return false;
    }
    std::lock_guard Lock(DeferredMutex);
    DeferredRelease Entry;
    Entry.Sequence = NextDeferredSequence++;
    Entry.CompletionFence = Fence;
    Entry.Resource = std::move(Resource);
    DeferredReleases.push_back(std::move(Entry));
    return true;
}

bool VulkanDevice::deferRelease(std::shared_ptr<void> Resource,
                                const std::shared_ptr<RSemaphore> &CompletionSemaphore,
                                uint64_t CompletionValue) {
    if (!Resource || !Capabilities.TimelineSemaphores) {
        return false;
    }
    auto *Semaphore = static_cast<VulkanSemaphore *>(CompletionSemaphore.get());
    if (!Semaphore || !Semaphore->isTimeline()) {
        return false;
    }
    std::lock_guard Lock(DeferredMutex);
    DeferredRelease Entry;
    Entry.Sequence = NextDeferredSequence++;
    Entry.CompletionValue = CompletionValue;
    Entry.CompletionSemaphore = CompletionSemaphore;
    Entry.Resource = std::move(Resource);
    DeferredReleases.push_back(std::move(Entry));
    return true;
}

void VulkanDevice::drainDeferredReleases() noexcept {
    std::vector<DeferredRelease> Draining;
    {
        std::lock_guard Lock(DeferredMutex);
        Draining = std::move(DeferredReleases);
        DeferredReleases.clear();
    }
    Draining.clear();   // 锁外析构
}

void VulkanDevice::collectDeferredReleases() {
    std::vector<DeferredRelease> Done;
    {
        std::lock_guard Lock(DeferredMutex);
        for (auto It = DeferredReleases.begin(); It != DeferredReleases.end();) {
            bool Ready = false;
            if (It->CompletionFence) {
                Ready = It->CompletionFence->isSignaled();
            } else if (It->CompletionSemaphore) {
                try {
                    Ready = static_cast<VulkanSemaphore *>(It->CompletionSemaphore.get())->getCompletedValue() >=
                            It->CompletionValue;
                } catch (...) {
                    Ready = false;
                }
            } else {
                // 评审修复: 无完成原语的条目(入口已拒绝, 此分支为防御)不再
                // 判 Ready —— 留到设备销毁时 drainDeferredReleases 统一释放。
                Ready = false;
            }
            if (Ready) {
                Done.push_back(std::move(*It));
                It = DeferredReleases.erase(It);
            } else {
                ++It;
            }
        }
    }
    Done.clear();   // 锁外析构
}

void VulkanDevice::waitIdle() {
    handle().waitIdle();
    drainDeferredReleases();
    MemoryAllocator->releaseCachedPages();
    for (const auto &Queue : { GraphicsQueue, ComputeQueue, TransferQueue }) {
        if (Queue) {
            Queue->poll();
        }
    }
    // 末尾触发一次 defrag(内部含廉价快速路径, 碎片量不足直接返回). 此时
    // GPU 已空闲、延迟释放已结清、空页已回收, 满足 defrag 前置条件; 其独占
    // 队列提交/等待位于既有释放逻辑之后, 不影响它们. shutdown 路径同样经
    // 此处触发: 彼时设备仍有效(Device.reset() 在 waitIdle 返回之后), 且
    // RhiSystem::shutdown 已先停提交线程, 无并发队列提交; 整理出的内存页
    // 随后随设备正常析构.
    (void)MemoryAllocator->defragment();
}

// ===========================================================================
// 执行 / 查询 / 呈现
// ===========================================================================

std::shared_ptr<RCommandList> VulkanDevice::createCommandList(const CommandListDescriptor &Desc) {
    requireReady();
    if (Desc.Level == ECommandListLevel::Primary && Desc.Inheritance) {
        throw std::invalid_argument("一级命令列表不能声明渲染继承");
    }
    if (Desc.Inheritance && Desc.QueueType != ECommandQueueType::Graphics) {
        throw std::invalid_argument("渲染继承仅适用于图形二级命令列表");
    }
    return std::make_shared<VulkanCommandList>(this, Desc);
}

std::shared_ptr<RQueue> VulkanDevice::getQueue(ECommandQueueType Type, uint32_t Index) {
    if (Index != 0) {
        return {};
    }
    switch (Type) {
        case ECommandQueueType::Graphics: return GraphicsQueue;
        case ECommandQueueType::Compute:  return ComputeQueue;
        case ECommandQueueType::Copy:     return TransferQueue;
    }
    return {};
}

std::shared_ptr<RQueryPool> VulkanDevice::createQueryPool(const QueryPoolDescriptor &Desc) {
    requireReady();
    return std::make_shared<VulkanQueryPool>(this, Desc);
}

std::shared_ptr<RSwapchain> VulkanDevice::createSwapchain(const SwapchainDescriptor &Desc) {
    requireReady();
    return std::make_shared<VulkanSwapchain>(this, Desc);
}

std::optional<SwapchainCapabilities> VulkanDevice::getSwapchainCapabilities() const {
    if (!Context->Surface) {
        return std::nullopt;
    }
    auto &PD = Context->PhysicalDevices[AdapterIndex];
    SwapchainCapabilities Out{};
    const auto Caps = PD.getSurfaceCapabilitiesKHR(*Context->Surface->Handle);
    Out.MinImageCount = Caps.minImageCount;
    Out.MaxImageCount = Caps.maxImageCount;
    if (Caps.currentExtent.width != UINT32_MAX) {
        Out.MinWidth = Out.MaxWidth = Caps.currentExtent.width;
        Out.MinHeight = Out.MaxHeight = Caps.currentExtent.height;
    } else {
        Out.MinWidth = Caps.minImageExtent.width;
        Out.MaxWidth = Caps.maxImageExtent.width;
        Out.MinHeight = Caps.minImageExtent.height;
        Out.MaxHeight = Caps.maxImageExtent.height;
    }
    for (const auto &F : PD.getSurfaceFormatsKHR(*Context->Surface->Handle)) {
        const EFormat Format = fromVkFormat(F.format);
        if (Format == EFormat::Undefined) {
            continue;
        }
        Out.Formats.push_back({ Format, fromVkColorSpace(F.colorSpace) });
    }
    for (const auto &M : PD.getSurfacePresentModesKHR(*Context->Surface->Handle)) {
        Out.PresentModes.push_back(fromVkPresentMode(M));
    }
    return Out;
}

// ===========================================================================
// 绑定 / 管线(委托给 VulkanBindGroup / VulkanPipeline)
// ===========================================================================

std::shared_ptr<RBindGroupLayout> VulkanDevice::createBindGroupLayout(const BindGroupLayoutDescriptor &Desc) {
    return createVulkanBindGroupLayout(*this, Desc);
}

std::shared_ptr<RBindGroup> VulkanDevice::createBindGroup(const BindGroupDescriptor &Desc) {
    return createVulkanBindGroup(*this, Desc);
}

std::shared_ptr<RPipelineLayout> VulkanDevice::createPipelineLayout(const PipelineLayoutDescriptor &Desc) {
    return createVulkanPipelineLayout(*this, Desc);
}

std::shared_ptr<RPipelineCache> VulkanDevice::createPipelineCache(const PipelineCacheDescriptor &Desc) {
    return createVulkanPipelineCache(*this, Desc);
}

std::shared_ptr<RPipeline> VulkanDevice::createGraphicsPipeline(const GraphicsPipelineDescriptor &Desc) {
    return createVulkanGraphicsPipeline(*this, Desc);
}

std::shared_ptr<RPipeline> VulkanDevice::createComputePipeline(const ComputePipelineDescriptor &Desc) {
    return createVulkanComputePipeline(*this, Desc);
}

std::shared_ptr<RPipeline> VulkanDevice::createRayTracingPipeline(const RayTracingPipelineDescriptor &Desc) {
    return createVulkanRayTracingPipeline(*this, Desc);
}

// ===========================================================================
// 渲染通道缓存(兼容 beginRendering 的隐式单 subpass 通道)
// ===========================================================================

vk::RenderPass VulkanDevice::getRenderPass(const RenderingInfo &Info) {
    std::string Key = "R";
    std::vector<vk::AttachmentDescription> Attachments;
    std::vector<vk::AttachmentReference> ColorRefs;
    std::vector<vk::AttachmentReference> ResolveRefs;
    std::optional<vk::AttachmentReference> DepthRef;

    auto Append = [&](vk::Format Format, vk::SampleCountFlagBits Samples,
                      vk::AttachmentLoadOp LoadOp, vk::AttachmentStoreOp StoreOp,
                      vk::ImageLayout Initial, vk::ImageLayout Final) -> uint32_t {
        Attachments.push_back({ {}, Format, Samples, LoadOp, StoreOp,
                                vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                Initial, Final });
        // 评审修复: initial/final 布局此前不入键 —— 同格式不同 initialLayout
        // 复用同一 RenderPass, 1.0 回退路径 vkCmdBeginRenderPass 布局失配
        // (VUID-vkCmdBeginRenderPass-initialLayout-00899 类)。
        Key += std::to_string(static_cast<uint32_t>(Format)) + "/" +
               std::to_string(static_cast<uint32_t>(Samples)) + "/" +
               std::to_string(static_cast<uint32_t>(LoadOp)) + "/" +
               std::to_string(static_cast<uint32_t>(StoreOp)) + "/" +
               std::to_string(static_cast<uint32_t>(Initial)) + "/" +
               std::to_string(static_cast<uint32_t>(Final)) + ";";
        return static_cast<uint32_t>(Attachments.size() - 1);
    };

    for (const auto &C : Info.Colors) {
        const auto *View = vkView(C.View);
        const vk::Format Format = effectiveViewFormat(View);
        const auto Samples = toVkSampleCount(vkImg(View->getImage())->getDescriptor().Samples);
        const uint32_t Index = Append(Format, Samples, toVkLoadOp(C.LoadOp), toVkStoreOp(C.StoreOp),
                                      mapResourceState(C.InitialState).Layout,
                                      vk::ImageLayout::eColorAttachmentOptimal);
        ColorRefs.push_back({ Index, vk::ImageLayout::eColorAttachmentOptimal });
        if (C.ResolveView) {
            const auto *Resolve = vkView(C.ResolveView);
            const uint32_t ResolveIndex = Append(effectiveViewFormat(Resolve), vk::SampleCountFlagBits::e1,
                                                 vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                                 vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal);
            ResolveRefs.push_back({ ResolveIndex, vk::ImageLayout::eColorAttachmentOptimal });
        } else {
            ResolveRefs.push_back({ VK_ATTACHMENT_UNUSED, vk::ImageLayout::eUndefined });
        }
    }
    if (Info.DepthStencil && Info.DepthStencil->View) {
        const auto *View = vkView(Info.DepthStencil->View);
        const vk::Format Format = effectiveViewFormat(View);
        const auto Samples = toVkSampleCount(vkImg(View->getImage())->getDescriptor().Samples);
        const auto &DS = *Info.DepthStencil;
        const uint32_t Index = Append(Format, Samples, toVkLoadOp(DS.Depth.LoadOp), toVkStoreOp(DS.Depth.StoreOp),
                                      mapResourceState(DS.InitialState).Layout,
                                      vk::ImageLayout::eDepthStencilAttachmentOptimal);
        DepthRef = vk::AttachmentReference{ Index, vk::ImageLayout::eDepthStencilAttachmentOptimal };
    }

    auto It = RenderPassCache.find(Key);
    if (It != RenderPassCache.end()) {
        return *It->second;
    }
    vk::SubpassDescription Subpass{};
    Subpass.pipelineBindPoint = vk::PipelineBindPoint::eGraphics;
    Subpass.colorAttachmentCount = static_cast<uint32_t>(ColorRefs.size());
    Subpass.pColorAttachments = ColorRefs.data();
    Subpass.pResolveAttachments = ResolveRefs.data();
    Subpass.pDepthStencilAttachment = DepthRef ? &*DepthRef : nullptr;
    const std::array<vk::SubpassDescription, 1> Subpasses{ Subpass };
    vk::RenderPassCreateInfo CreateInfo({}, Attachments, Subpasses);
    vk::raii::RenderPass Pass = handle().createRenderPass(CreateInfo);
    VkRenderPass Raw = *Pass;
    RenderPassCache.emplace(std::move(Key), std::move(Pass));
    return Raw;
}

vk::RenderPass VulkanDevice::getRenderPassForSignature(const RenderingSignature &Signature) {
    std::string Key = "S";
    std::vector<vk::AttachmentDescription> Attachments;
    std::vector<vk::AttachmentReference> ColorRefs;
    const vk::SampleCountFlagBits Samples = toVkSampleCount(Signature.Samples);
    for (uint32_t I = 0; I < Signature.ColorAttachmentCount; ++I) {
        const vk::Format Format = toVkFormat(Signature.ColorFormats[I]);
        Key += std::to_string(static_cast<uint32_t>(Format)) + "/";
        Attachments.push_back({ {}, Format, Samples,
                                vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal });
        ColorRefs.push_back({ I, vk::ImageLayout::eColorAttachmentOptimal });
    }
    std::optional<vk::AttachmentReference> DepthRef;
    if (Signature.DepthFormat != EFormat::Undefined || Signature.StencilFormat != EFormat::Undefined) {
        const vk::Format Format = Signature.DepthFormat != EFormat::Undefined
            ? toVkFormat(Signature.DepthFormat) : toVkFormat(Signature.StencilFormat);
        Key += std::to_string(static_cast<uint32_t>(Format));
        Attachments.push_back({ {}, Format, Samples,
                                vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                vk::AttachmentLoadOp::eDontCare, vk::AttachmentStoreOp::eDontCare,
                                vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal });
        DepthRef = vk::AttachmentReference{ static_cast<uint32_t>(Attachments.size() - 1),
                                            vk::ImageLayout::eDepthStencilAttachmentOptimal };
    }
    auto It = RenderPassCache.find(Key);
    if (It != RenderPassCache.end()) {
        return *It->second;
    }
    vk::SubpassDescription Subpass{};
    Subpass.pipelineBindPoint = vk::PipelineBindPoint::eGraphics;
    Subpass.colorAttachmentCount = static_cast<uint32_t>(ColorRefs.size());
    Subpass.pColorAttachments = ColorRefs.data();
    Subpass.pDepthStencilAttachment = DepthRef ? &*DepthRef : nullptr;
    const std::array<vk::SubpassDescription, 1> Subpasses{ Subpass };
    vk::RenderPassCreateInfo CreateInfo({}, Attachments, Subpasses);
    vk::raii::RenderPass Pass = handle().createRenderPass(CreateInfo);
    VkRenderPass Raw = *Pass;
    RenderPassCache.emplace(std::move(Key), std::move(Pass));
    return Raw;
}

vk::raii::Framebuffer VulkanDevice::createFramebuffer(vk::RenderPass RenderPass,
                                                      const std::vector<vk::ImageView> &Views,
                                                      uint32_t Width, uint32_t Height, uint32_t Layers) {
    vk::FramebufferCreateInfo Info({}, RenderPass, Views, Width, Height, Layers);
    return handle().createFramebuffer(Info);
}

// ===========================================================================
// 瞬态堆 / renderpass 对象
// ===========================================================================

std::shared_ptr<RTransientHeap> VulkanDevice::createTransientHeap(const TransientHeapDescriptor &Desc) {
    requireReady();
    return VulkanTransientHeap::create(*this, Desc);
}

// ===========================================================================
// 加速结构
// ===========================================================================

VulkanAccelerationStructure::VulkanAccelerationStructure(VulkanDevice *InDevice,
                                                         vk::raii::AccelerationStructureKHR &&InHandle,
                                                         uint64_t InAddress)
    : Device(InDevice), Handle(std::move(InHandle)), Address(InAddress) {
    NativeHandle = toVoidHandle(static_cast<VkAccelerationStructureKHR>(*Handle));
}

std::shared_ptr<RAccelerationStructure> VulkanDevice::createAccelerationStructure(
    const AccelerationStructureDescriptor &Desc) {
    requireReady();
    if (!Capabilities.AccelerationStructure || !Desc.Buffer) {
        return {};
    }
    const auto CreateFnPtr = handle().getProcAddr("vkCreateAccelerationStructureKHR");
    const auto AddrFnPtr = handle().getProcAddr("vkGetAccelerationStructureDeviceAddressKHR");
    if (!CreateFnPtr || !AddrFnPtr) {
        return {};
    }
    auto CreateFn = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(CreateFnPtr);
    auto AddrFn = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(AddrFnPtr);
    auto *Buffer = static_cast<VulkanBuffer *>(Desc.Buffer.get());
    const DeviceSizeType Size = Desc.Size != 0 ? Desc.Size
                                               : Buffer->getDescriptor().Size - Desc.Offset;
    VkAccelerationStructureCreateInfoKHR Info{};
    Info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    Info.buffer = static_cast<VkBuffer>(Buffer->vkBuffer());
    Info.offset = Desc.Offset;
    Info.size = Size;
    Info.type = Desc.Type == EAccelerationStructureType::TopLevel
                    ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
                    : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VkAccelerationStructureKHR Raw = VK_NULL_HANDLE;
    if (CreateFn(static_cast<VkDevice>(*handle()), &Info, nullptr, &Raw) != VK_SUCCESS || Raw == VK_NULL_HANDLE) {
        return {};
    }
    vk::raii::AccelerationStructureKHR AS(handle(), Raw);
    VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
    AddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddrInfo.accelerationStructure = Raw;
    const uint64_t Address = AddrFn(static_cast<VkDevice>(*handle()), &AddrInfo);
    return std::make_shared<VulkanAccelerationStructure>(this, std::move(AS), Address);
}

std::shared_ptr<RRenderPass> VulkanDevice::createRenderPass(const RenderPassDescriptor &Desc) {
    std::vector<vk::AttachmentDescription> Attachments;
    Attachments.reserve(Desc.Attachments.size());
    for (const auto &A : Desc.Attachments) {
        Attachments.push_back({ {}, toVkFormat(A.Format), toVkSampleCount(A.Samples),
                                toVkLoadOp(A.LoadOp), toVkStoreOp(A.StoreOp),
                                toVkLoadOp(A.StencilLoadOp), toVkStoreOp(A.StencilStoreOp),
                                mapResourceState(A.InitialState).Layout, mapResourceState(A.FinalState).Layout });
    }
    struct RefRange {
        uint32_t ColorBegin = 0, ColorCount = 0;
        uint32_t InputBegin = 0, InputCount = 0;
        uint32_t ResolveBegin = 0, ResolveCount = 0;
        uint32_t DepthIndex = 0;
        bool HasDepth = false;
    };
    std::vector<vk::AttachmentReference> AllRefs;
    std::vector<RefRange> Ranges(Desc.Subpasses.size());
    for (size_t I = 0; I < Desc.Subpasses.size(); ++I) {
        const auto &Sub = Desc.Subpasses[I];
        Ranges[I].ColorBegin = static_cast<uint32_t>(AllRefs.size());
        for (uint32_t Ref : Sub.ColorAttachmentRefs) AllRefs.push_back({ Ref, vk::ImageLayout::eColorAttachmentOptimal });
        Ranges[I].ColorCount = static_cast<uint32_t>(Sub.ColorAttachmentRefs.size());
        Ranges[I].InputBegin = static_cast<uint32_t>(AllRefs.size());
        for (uint32_t Ref : Sub.InputRefs) AllRefs.push_back({ Ref, vk::ImageLayout::eShaderReadOnlyOptimal });
        Ranges[I].InputCount = static_cast<uint32_t>(Sub.InputRefs.size());
        Ranges[I].ResolveBegin = static_cast<uint32_t>(AllRefs.size());
        for (uint32_t Ref : Sub.ResolveRefs) AllRefs.push_back({ Ref, vk::ImageLayout::eColorAttachmentOptimal });
        Ranges[I].ResolveCount = static_cast<uint32_t>(Sub.ResolveRefs.size());
        if (Sub.DepthStencilRef) {
            Ranges[I].HasDepth = true;
            Ranges[I].DepthIndex = static_cast<uint32_t>(AllRefs.size());
            AllRefs.push_back({ *Sub.DepthStencilRef, vk::ImageLayout::eDepthStencilAttachmentOptimal });
        }
    }
    std::vector<vk::SubpassDescription> Subpasses(Desc.Subpasses.size());
    for (size_t I = 0; I < Desc.Subpasses.size(); ++I) {
        const auto &R = Ranges[I];
        Subpasses[I].pipelineBindPoint = vk::PipelineBindPoint::eGraphics;
        Subpasses[I].colorAttachmentCount = R.ColorCount;
        Subpasses[I].pColorAttachments = AllRefs.data() + R.ColorBegin;
        Subpasses[I].inputAttachmentCount = R.InputCount;
        Subpasses[I].pInputAttachments = AllRefs.data() + R.InputBegin;
        Subpasses[I].pResolveAttachments = AllRefs.data() + R.ResolveBegin;
        Subpasses[I].pDepthStencilAttachment = R.HasDepth ? AllRefs.data() + R.DepthIndex : nullptr;
    }
    vk::RenderPassCreateInfo Info({}, Attachments, Subpasses);
    vk::raii::RenderPass Pass = handle().createRenderPass(Info);
    return std::make_shared<VulkanRenderPass>(this, Desc, std::move(Pass));
}

VulkanRenderPass::VulkanRenderPass(VulkanDevice *InDevice, const RenderPassDescriptor &InDesc,
                                   vk::raii::RenderPass &&InHandle)
    : Device(InDevice), Desc(InDesc), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkRenderPass>(*Handle));
}

std::shared_ptr<RFramebuffer> VulkanDevice::createFramebuffer(const FramebufferDescriptor &Desc) {
    if (!Desc.RenderPass) {
        throw std::runtime_error("createFramebuffer: 缺少 RenderPass");
    }
    std::vector<vk::ImageView> Views;
    Views.reserve(Desc.Attachments.size());
    for (const auto &A : Desc.Attachments) {
        Views.push_back(vkView(A)->vkImageView());
    }
    vk::FramebufferCreateInfo Info({}, static_cast<VulkanRenderPass *>(Desc.RenderPass.get())->vkRenderPass(),
                                   Views, Desc.Width, Desc.Height, Desc.Layers);
    vk::raii::Framebuffer Framebuffer = handle().createFramebuffer(Info);
    return std::make_shared<VulkanFramebuffer>(this, Desc.RenderPass, std::move(Framebuffer));
}

VulkanFramebuffer::VulkanFramebuffer(VulkanDevice *InDevice, std::shared_ptr<RRenderPass> InRenderPass,
                                     vk::raii::Framebuffer &&InHandle)
    : Device(InDevice), RenderPass(std::move(InRenderPass)), Handle(std::move(InHandle)) {
    NativeHandle = toVoidHandle(static_cast<VkFramebuffer>(*Handle));
}

} // namespace pictor::rhi
