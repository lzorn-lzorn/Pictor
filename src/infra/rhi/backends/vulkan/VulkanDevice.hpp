// VulkanDevice.hpp — 设备与全部 RHI 资源对象.
//
// 所有权模型(性能优化):
//   - 接口层 shared_ptr 表达所有权与跨线程生命周期安全;
//   - 后端对象内部一律持裸指针 VulkanDevice*(引擎契约: 设备长于资源),
//     命令录制热路径在边界处一次截断为原始 Vk 句柄, 不再产生引用计数流量;
//   - 跨线程交接一律 std::move(提交队列、帧槽位);
//   - 在途保活由 录制期 RetainedResources + 队列 PendingSubmission +
//     deferRelease 延迟释放 三个机制兜底。

#pragma once

// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Rhi.hpp"
#include "VulkanContext.hpp"
#include "VulkanConversions.hpp"
#include "VulkanMemoryAllocator.hpp"
#include "VulkanDescriptorAllocator.hpp"
#include "VulkanSync.hpp"

#include <vulkan/vulkan_raii.hpp>

namespace pictor::rhi {

class VulkanDevice;
class VulkanCommandList;
class VulkanSwapchain;
class VulkanTransientHeap;

// ===========================================================================
// 资源对象
// ===========================================================================

class VulkanBuffer final : public RBuffer {
public:
    // 子分配缓冲(默认路径)
    VulkanBuffer(VulkanDevice *Device, const BufferDescriptor &Desc,
                 vk::raii::Buffer &&Handle, std::shared_ptr<VulkanMemoryAllocation> Memory);
    // placed 缓冲(显存由堆持有)
    VulkanBuffer(VulkanDevice *Device, const BufferDescriptor &Desc,
                 vk::raii::Buffer &&Handle, const std::shared_ptr<RTransientHeap> &Heap,
                 DeviceSizeType Offset, DeviceSizeType Size);
    ~VulkanBuffer() override;

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const BufferDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] void *map(DeviceSizeType Offset = 0, DeviceSizeType Size = 0) override;
    void unmap() override;
    void flush(DeviceSizeType Offset, DeviceSizeType Size) override;
    void invalidate(DeviceSizeType Offset, DeviceSizeType Size) override;
    [[nodiscard]] uint64_t getDeviceAddress() const noexcept override { return DeviceAddress; }

    [[nodiscard]] vk::Buffer vkBuffer() const noexcept { return *Handle; }

private:
    // 注: placed 子分配的释放权归 RDG 执行器(RdgExecutor 在资源 LastPass /
    // releaseTransient 时交还堆区间); 缓冲析构不得再次释放, 否则堆自由区间
    // 表被双重释放污染, 后续帧出现重叠子分配(资源内存别名 → 渲染错乱)。
    VulkanDevice *Device = nullptr;
    BufferDescriptor Desc;
    vk::raii::Buffer Handle{nullptr};
    std::shared_ptr<VulkanMemoryAllocation> Memory;         // 子分配(可空)
    std::shared_ptr<VulkanTransientHeap> PlacedHeap;        // placed(可空)
    DeviceSizeType PlacedOffset{0};
    DeviceSizeType PlacedSize{0};
    uint64_t DeviceAddress{0};
    void *NativeHandle = nullptr;
};

class VulkanImage final : public RImage {
public:
    // 专用显存(默认)
    [[nodiscard]] static std::shared_ptr<VulkanImage> create(VulkanDevice *Device, const ImageDescriptor &Desc);
    // 未绑定(placed 第一步); EnableAliasing 附加 VK_IMAGE_CREATE_ALIAS_BIT
    [[nodiscard]] static std::shared_ptr<VulkanImage> createUnbound(VulkanDevice *Device, const ImageDescriptor &Desc,
                                                                    bool EnableAliasing);
    // 外部图像(交换链后备缓冲)
    [[nodiscard]] static std::shared_ptr<VulkanImage> wrapExternal(VulkanDevice *Device, const ImageDescriptor &Desc,
                                                                   VkImage Image);
    ~VulkanImage() override;

    VulkanImage(const VulkanImage &) = delete;
    VulkanImage &operator=(const VulkanImage &) = delete;

    // placed: 绑定到瞬态堆区间
    void bindPlacedMemory(const std::shared_ptr<RTransientHeap> &Heap, DeviceSizeType Offset);
    [[nodiscard]] MemoryRequirements getMemoryRequirements() const;

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const ImageDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] bool isValid() const noexcept override { return Raw != nullptr; }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }

    [[nodiscard]] vk::Image vkImage() const noexcept { return Raw; }
    // 语义: "显存是否已绑定"。Owned 是 VkImage 对象本身(创建即有, 与显存
    // 绑定无关); 绑定来源只有两条: 独立分配(Dedicated)或瞬态堆放置(PlacedHeap)。
    [[nodiscard]] bool isMemoryBound() const noexcept { return External || *Dedicated || PlacedHeap != nullptr; }

    // make_shared 需要公有构造(经静态 create/createUnbound/wrapExternal 使用)
    VulkanImage(VulkanDevice *Device, const ImageDescriptor &Desc, bool EnableAliasing, bool BindMemory);

private:
    // 注: placed 子分配释放权归 RDG 执行器, 图像析构不得二次释放(同 VulkanBuffer)。
    VulkanDevice *Device = nullptr;
    ImageDescriptor Desc;
    std::optional<vk::raii::Image> Owned;
    vk::raii::DeviceMemory Dedicated{nullptr};
    std::shared_ptr<VulkanTransientHeap> PlacedHeap;
    DeviceSizeType PlacedOffset{0};
    DeviceSizeType PlacedSize{0};
    VkImage Raw = nullptr;
    bool External = false;
    void *NativeHandle = nullptr;
};

class VulkanImageView final : public RImageView {
public:
    VulkanImageView(VulkanDevice *Device, const ImageViewDescriptor &Desc, vk::raii::ImageView &&Handle);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const ImageViewDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] const std::shared_ptr<RImage> &getImage() const noexcept override { return Image; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::ImageView vkImageView() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    ImageViewDescriptor Desc;
    std::shared_ptr<RImage> Image;
    vk::raii::ImageView Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanSampler final : public RSampler {
public:
    VulkanSampler(VulkanDevice *Device, const SamplerDescriptor &Desc, vk::raii::Sampler &&Handle);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const SamplerDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::Sampler vkSampler() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    SamplerDescriptor Desc;
    vk::raii::Sampler Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanShader final : public RShader {
public:
    VulkanShader(VulkanDevice *Device, const ShaderDescriptor &Desc, vk::raii::ShaderModule &&Handle);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] EShaderStage_t getStage() const noexcept override { return Stage; }
    [[nodiscard]] uint64_t getContentHash() const noexcept override { return ContentHash; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::ShaderModule vkModule() const noexcept { return *Handle; }
    [[nodiscard]] const std::string &entryPoint() const noexcept { return EntryPoint; }

private:
    VulkanDevice *Device = nullptr;
    EShaderStage_t Stage{EShaderStage_t::Vertex};
    uint64_t ContentHash = 0;
    std::string EntryPoint{"main"};
    std::string DebugName;
    vk::raii::ShaderModule Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanTexture final : public RTexture {
public:
    VulkanTexture(VulkanDevice *Device, std::shared_ptr<RImage> Image,
                  std::shared_ptr<RImageView> View, std::shared_ptr<RSampler> Sampler);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const std::shared_ptr<RImage> &getImage() const noexcept override { return Image; }
    [[nodiscard]] const std::shared_ptr<RImageView> &getImageView() const noexcept override { return View; }
    [[nodiscard]] const std::shared_ptr<RSampler> &getSampler() const noexcept override { return Sampler; }
    [[nodiscard]] bool isValid() const noexcept override { return Image && View && Sampler; }

private:
    VulkanDevice *Device = nullptr;
    std::shared_ptr<RImage> Image;
    std::shared_ptr<RImageView> View;
    std::shared_ptr<RSampler> Sampler;
};

// ===========================================================================
// 绑定 / 管线
// ===========================================================================

class VulkanBindGroupLayout final : public RBindGroupLayout {
public:
    VulkanBindGroupLayout(VulkanDevice *Device, const BindGroupLayoutDescriptor &Desc,
                          vk::raii::DescriptorSetLayout &&Handle,
                          uint64_t CompatibilityHash, std::vector<std::byte> CompatibilityKey);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] std::span<const BindGroupLayoutEntry> getEntries() const noexcept override { return Entries; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] uint64_t getCompatibilityHash() const noexcept override { return CompatibilityHash; }
    [[nodiscard]] std::span<const std::byte> getCompatibilityKey() const noexcept override { return CompatibilityKey; }
    [[nodiscard]] vk::DescriptorSetLayout vkLayout() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    std::vector<BindGroupLayoutEntry> Entries;
    uint64_t CompatibilityHash = 0;
    std::vector<std::byte> CompatibilityKey;
    std::string DebugName;
    vk::raii::DescriptorSetLayout Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanBindGroup final : public RBindGroup {
public:
    VulkanBindGroup(VulkanDevice *Device, std::shared_ptr<RBindGroupLayout> Layout,
                    VulkanDescriptorAllocation Allocation,
                    std::vector<vk::raii::BufferView> TexelBufferViews,
                    std::vector<std::shared_ptr<RBuffer>> KeepAliveBuffers,
                    std::vector<std::shared_ptr<RImageView>> KeepAliveViews,
                    std::vector<std::shared_ptr<RSampler>> KeepAliveSamplers);
    ~VulkanBindGroup() override;
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const std::shared_ptr<RBindGroupLayout> &getLayout() const noexcept override { return Layout; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(Allocation.Set); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::DescriptorSet vkSet() const noexcept { return Allocation.vkSet(); }

private:
    VulkanDevice *Device = nullptr;
    std::shared_ptr<RBindGroupLayout> Layout;
    VulkanDescriptorAllocation Allocation;
    std::vector<vk::raii::BufferView> TexelBufferViews;
    std::vector<std::shared_ptr<RBuffer>> KeepAliveBuffers;
    std::vector<std::shared_ptr<RImageView>> KeepAliveViews;
    std::vector<std::shared_ptr<RSampler>> KeepAliveSamplers;
    void *NativeHandle = nullptr;
};

class VulkanPipelineLayout final : public RPipelineLayout {
public:
    VulkanPipelineLayout(VulkanDevice *Device, const PipelineLayoutDescriptor &Desc,
                         vk::raii::PipelineLayout &&Handle,
                         uint64_t CompatibilityHash, std::vector<std::byte> CompatibilityKey);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] uint32_t getBindGroupLayoutCount() const noexcept override;
    [[nodiscard]] const std::shared_ptr<RBindGroupLayout> &getBindGroupLayout(uint32_t Index) const override;
    [[nodiscard]] bool supportsPushConstants(EShaderStage Stages, uint32_t Offset, uint32_t Size) const noexcept override;
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] uint64_t getCompatibilityHash() const noexcept override { return CompatibilityHash; }
    [[nodiscard]] std::span<const std::byte> getCompatibilityKey() const noexcept override { return CompatibilityKey; }
    [[nodiscard]] vk::PipelineLayout vkLayout() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    std::vector<std::shared_ptr<RBindGroupLayout>> Layouts;
    std::vector<PushConstantRange> Ranges;
    uint64_t CompatibilityHash = 0;
    std::vector<std::byte> CompatibilityKey;
    std::string DebugName;
    vk::raii::PipelineLayout Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanPipelineCache final : public RPipelineCache {
public:
    VulkanPipelineCache(VulkanDevice *Device, const PipelineCacheDescriptor &Desc);
    void merge(std::span<const std::shared_ptr<RPipelineCache>> Sources) override;
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] std::vector<std::byte> serialize() const override;
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] vk::PipelineCache vkCache() const noexcept { return *Handle; }
    [[nodiscard]] const vk::raii::PipelineCache &raiiCache() const noexcept { return Handle; }
    [[nodiscard]] std::mutex &mutex() const noexcept { return Mutex; }

private:
    VulkanDevice *Device = nullptr;
    vk::raii::PipelineCache Handle{nullptr};
    mutable std::mutex Mutex;
};

class VulkanPipeline final : public RPipeline {
public:
    VulkanPipeline(VulkanDevice *Device, EPipelineType Type,
                   std::shared_ptr<RPipelineLayout> Layout,
                   RenderingSignature Rendering,
                   EDynamicStates DynamicStates,
                   EPrimitiveTopology PrimitiveTopology,
                   bool UsesMeshShaders,
                   uint64_t CacheKey,
                   std::string DebugName,
                   vk::raii::Pipeline &&Handle,
                   uint32_t RayTracingGroupCount = 0);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] EPipelineType getType() const noexcept override { return Type; }
    [[nodiscard]] const std::shared_ptr<RPipelineLayout> &getLayout() const noexcept override { return Layout; }
    [[nodiscard]] EDynamicStates getDynamicStates() const noexcept override { return DynamicStates; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] uint64_t getCacheKey() const noexcept override { return CacheKey; }
    [[nodiscard]] const std::string &getDebugName() const noexcept override { return DebugName; }
    [[nodiscard]] const RenderingSignature &renderingSignature() const noexcept { return Rendering; }
    [[nodiscard]] EPrimitiveTopology primitiveTopology() const noexcept { return PrimitiveTopology; }
    [[nodiscard]] bool usesMeshShaders() const noexcept { return UsesMeshShaders; }
    [[nodiscard]] uint32_t rayTracingGroupCount() const noexcept { return RayTracingGroupCount; }
    [[nodiscard]] vk::Pipeline vkPipeline() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    EPipelineType Type{EPipelineType::Graphics};
    std::shared_ptr<RPipelineLayout> Layout;
    RenderingSignature Rendering{};
    EDynamicStates DynamicStates{};
    EPrimitiveTopology PrimitiveTopology{EPrimitiveTopology::TriangleList};
    bool UsesMeshShaders = false;
    uint64_t CacheKey = 0;
    std::string DebugName;
    vk::raii::Pipeline Handle{nullptr};
    uint32_t RayTracingGroupCount = 0;
    void *NativeHandle = nullptr;
};

class VulkanRenderPass final : public RRenderPass {
public:
    VulkanRenderPass(VulkanDevice *Device, const RenderPassDescriptor &Desc, vk::raii::RenderPass &&Handle);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const RenderPassDescriptor &getDescriptor() const noexcept override { return Desc; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::RenderPass vkRenderPass() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    RenderPassDescriptor Desc;
    vk::raii::RenderPass Handle{nullptr};
    void *NativeHandle = nullptr;
};

class VulkanFramebuffer final : public RFramebuffer {
public:
    VulkanFramebuffer(VulkanDevice *Device, std::shared_ptr<RRenderPass> RenderPass,
                      vk::raii::Framebuffer &&Handle);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] const std::shared_ptr<RRenderPass> &getRenderPass() const noexcept override { return RenderPass; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] vk::Framebuffer vkFramebuffer() const noexcept { return *Handle; }

private:
    VulkanDevice *Device = nullptr;
    std::shared_ptr<RRenderPass> RenderPass;
    vk::raii::Framebuffer Handle{nullptr};
    void *NativeHandle = nullptr;
};

// 光线追踪加速结构(仅 Capabilities.AccelerationStructure)
class VulkanAccelerationStructure final : public RAccelerationStructure {
public:
    VulkanAccelerationStructure(VulkanDevice *Device,
                                vk::raii::AccelerationStructureKHR &&Handle, uint64_t Address);
    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] uint64_t getDeviceAddress() const noexcept override { return Address; }
    [[nodiscard]] bool isValid() const noexcept override { return static_cast<bool>(*Handle); }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }
    [[nodiscard]] VkAccelerationStructureKHR vkAS() const noexcept { return static_cast<VkAccelerationStructureKHR>(*Handle); }

private:
    VulkanDevice *Device = nullptr;
    vk::raii::AccelerationStructureKHR Handle{nullptr};
    uint64_t Address = 0;
    void *NativeHandle = nullptr;
};

// ===========================================================================
// 设备
// ===========================================================================

class VulkanDevice final : public RDevice, public std::enable_shared_from_this<VulkanDevice> {
public:
    VulkanDevice(VulkanContextPtr Context, uint32_t AdapterIndex, AdapterInfo Adapter);
    ~VulkanDevice() override;

    VulkanDevice(const VulkanDevice &) = delete;
    VulkanDevice &operator=(const VulkanDevice &) = delete;

    // ---- 资源 ----
    std::shared_ptr<RBuffer> createBuffer(const BufferDescriptor &Desc) override;
    std::shared_ptr<RImage> createImage(const ImageDescriptor &Desc) override;
    std::shared_ptr<RImageView> createImageView(const ImageViewDescriptor &Desc) override;
    std::shared_ptr<RSampler> createSampler(const SamplerDescriptor &Desc = {}) override;
    std::shared_ptr<RTexture> createTexture(const TextureDescriptor &Desc) override;
    std::shared_ptr<RShader> createShader(const ShaderDescriptor &Desc) override;
    std::shared_ptr<RTransientHeap> createTransientHeap(const TransientHeapDescriptor &Desc) override;
    std::shared_ptr<RBuffer> createPlacedBuffer(const BufferDescriptor &Desc,
                                                const std::shared_ptr<RTransientHeap> &Heap,
                                                DeviceSizeType Offset) override;
    std::shared_ptr<RImage> createPlacedImage(const ImageDescriptor &Desc,
                                              const std::shared_ptr<RTransientHeap> &Heap,
                                              DeviceSizeType Offset) override;
    [[nodiscard]] std::optional<MemoryRequirements> getBufferMemoryRequirements(const BufferDescriptor &Desc) override;
    [[nodiscard]] std::optional<MemoryRequirements> getImageMemoryRequirements(const ImageDescriptor &Desc) override;

    // ---- 绑定 / 管线 / Pass ----
    std::shared_ptr<RBindGroupLayout> createBindGroupLayout(const BindGroupLayoutDescriptor &Desc) override;
    std::shared_ptr<RBindGroup> createBindGroup(const BindGroupDescriptor &Desc) override;
    std::shared_ptr<RPipelineLayout> createPipelineLayout(const PipelineLayoutDescriptor &Desc) override;
    std::shared_ptr<RPipelineCache> createPipelineCache(const PipelineCacheDescriptor &Desc = {}) override;
    std::shared_ptr<RPipeline> createGraphicsPipeline(const GraphicsPipelineDescriptor &Desc) override;
    std::shared_ptr<RPipeline> createComputePipeline(const ComputePipelineDescriptor &Desc) override;
    std::shared_ptr<RPipeline> createRayTracingPipeline(const RayTracingPipelineDescriptor &Desc) override;
    std::shared_ptr<RAccelerationStructure> createAccelerationStructure(const AccelerationStructureDescriptor &Desc) override;
    std::shared_ptr<RRenderPass> createRenderPass(const RenderPassDescriptor &Desc) override;
    std::shared_ptr<RFramebuffer> createFramebuffer(const FramebufferDescriptor &Desc) override;

    // ---- 同步 ----
    std::shared_ptr<RFence> createFence(bool Signaled = false) override;
    std::shared_ptr<RSemaphore> createSemaphore() override;
    std::shared_ptr<RSemaphore> createTimelineSemaphore(uint64_t InitialValue = 0) override;
    std::shared_ptr<REvent> createEvent() override;
    [[nodiscard]] bool deferRelease(std::shared_ptr<void> Resource, const std::shared_ptr<RFence> &Fence) override;
    [[nodiscard]] bool deferRelease(std::shared_ptr<void> Resource,
                                    const std::shared_ptr<RSemaphore> &CompletionSemaphore,
                                    uint64_t CompletionValue) override;
    void collectDeferredReleases() override;

    // ---- 执行 / 查询 / 呈现 ----
    std::shared_ptr<RCommandList> createCommandList(const CommandListDescriptor &Desc = {}) override;
    std::shared_ptr<RQueue> getQueue(ECommandQueueType Type, uint32_t Index = 0) override;
    std::shared_ptr<RQueryPool> createQueryPool(const QueryPoolDescriptor &Desc) override;
    std::shared_ptr<RSwapchain> createSwapchain(const SwapchainDescriptor &Desc) override;
    [[nodiscard]] std::optional<SwapchainCapabilities> getSwapchainCapabilities() const override;
    void waitIdle() override;
    [[nodiscard]] EDeviceStatus getStatus() const noexcept override;
    [[nodiscard]] const DeviceLimits &getLimits() const noexcept override { return Limits; }
    [[nodiscard]] const DeviceFeatures &getFeatures() const noexcept override { return Features; }
    [[nodiscard]] const BackendCapabilities &getCapabilities() const noexcept override { return Capabilities; }
    [[nodiscard]] const AdapterInfo &getAdapterInfo() const noexcept override { return Adapter; }
    [[nodiscard]] void *getNativeHandle() const override { return NativeHandle; }

    // ---- 内部(裸指针热路径的入口) ----
    [[nodiscard]] vk::raii::Device &handle() noexcept { return Context->Device; }
    [[nodiscard]] const VulkanContextPtr &context() const noexcept { return Context; }
    [[nodiscard]] uint32_t adapterIndex() const noexcept { return AdapterIndex; }
    [[nodiscard]] const vk::PhysicalDeviceMemoryProperties &memoryProperties() const noexcept { return MemoryProps; }
    // 光追管线属性(启用 RayTracing 能力时于构造期查询; 未启用为零值):
    // SBT 句柄尺寸/基对齐按设备实际值取用 —— 此前 traceRays 硬编码 32
    // (AMD 为 16), 句柄复制/地址步进错位(评审修复)。
    [[nodiscard]] const vk::PhysicalDeviceRayTracingPipelinePropertiesKHR &
    rayTracingPipelineProperties() const noexcept { return RtProps; }
    [[nodiscard]] const BackendCapabilities &capabilities() const noexcept { return Capabilities; }
    [[nodiscard]] const DeviceFeatures &features() const noexcept { return Features; }
    [[nodiscard]] const DeviceLimits &limits() const noexcept { return Limits; }
    [[nodiscard]] uint32_t findMemoryType(uint32_t TypeBits, vk::MemoryPropertyFlags Required,
                                          vk::MemoryPropertyFlags Preferred = {}) const;
    [[nodiscard]] const std::vector<uint32_t> &queueFamilies() const noexcept { return AllQueueFamilies; }
    [[nodiscard]] uint32_t graphicsFamily() const noexcept { return Context->GraphicsQueueFamilyIndex; }
    [[nodiscard]] uint32_t presentFamily() const noexcept { return Context->PresentQueueFamilyIndex; }
    [[nodiscard]] uint32_t queueFamily(ECommandQueueType Type) const noexcept;
    [[nodiscard]] VulkanQueue &graphicsQueue() noexcept { return *GraphicsQueue; }
    [[nodiscard]] VulkanQueue &presentQueue() noexcept { return *PresentQueue; }
    [[nodiscard]] VulkanMemoryAllocator &memoryAllocator() noexcept { return *MemoryAllocator; }
    [[nodiscard]] VulkanDescriptorAllocator &descriptorAllocator() noexcept { return *DescriptorAllocator; }
    void markDeviceLost() noexcept { Context->markDeviceLost(); }
    void requireReady() const;
    [[nodiscard]] vk::RenderPass getRenderPass(const RenderingInfo &Info);
    [[nodiscard]] vk::RenderPass getRenderPassForSignature(const RenderingSignature &Signature);
    [[nodiscard]] vk::raii::Framebuffer createFramebuffer(vk::RenderPass RenderPass,
                                                          const std::vector<vk::ImageView> &Views,
                                                          uint32_t Width, uint32_t Height, uint32_t Layers);
    // 调试对象命名(handle 可为指针或 64 位非分派句柄, 统一经 uintptr_t)
    template <typename HandleType>
    void setDebugName(uint64_t ObjectType, HandleType Handle, std::string_view Name) {
        if (!SetDebugUtilsObjectNameFn || Name.empty()) {
            return;
        }
        VkDebugUtilsObjectNameInfoEXT Info{};
        Info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        Info.objectType = static_cast<VkObjectType>(ObjectType);
        Info.objectHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(Handle));
        Info.pObjectName = Name.data();
        SetDebugUtilsObjectNameFn(static_cast<VkDevice>(*Context->Device), &Info);
    }
    [[nodiscard]] bool debugUtilsSupported() const noexcept { return DebugUtilsSupported; }

private:
    void populateLimits();
    struct DeferredRelease {
        uint64_t Sequence = 0;
        uint64_t CompletionValue = 0;
        std::shared_ptr<RSemaphore> CompletionSemaphore;
        std::shared_ptr<RFence> CompletionFence;
        std::shared_ptr<void> Resource;
    };
    void drainDeferredReleases() noexcept;

    VulkanContextPtr Context;
    uint32_t AdapterIndex = 0;
    AdapterInfo Adapter;
    vk::PhysicalDeviceMemoryProperties MemoryProps{};
    vk::PhysicalDeviceRayTracingPipelinePropertiesKHR RtProps{};
    DeviceLimits Limits{};
    DeviceFeatures Features{};
    BackendCapabilities Capabilities{};
    std::shared_ptr<VulkanQueue> GraphicsQueue;
    std::shared_ptr<VulkanQueue> ComputeQueue;
    std::shared_ptr<VulkanQueue> TransferQueue;
    std::shared_ptr<VulkanQueue> PresentQueue;
    std::vector<uint32_t> AllQueueFamilies;
    // raii 子对象必须早于 Context->Device 析构(引擎契约: Device 先于 RHI 销毁)
    std::unordered_map<std::string, vk::raii::RenderPass> RenderPassCache;
    std::unique_ptr<VulkanMemoryAllocator> MemoryAllocator;
    std::unique_ptr<VulkanDescriptorAllocator> DescriptorAllocator;
    std::mutex DeferredMutex;
    std::vector<DeferredRelease> DeferredReleases;
    uint64_t NextDeferredSequence = 0;
    bool DebugUtilsSupported = false;
    void *NativeHandle = nullptr;
    // 调试命名函数指针(设备级, getProcAddr 解析一次)
    PFN_vkSetDebugUtilsObjectNameEXT SetDebugUtilsObjectNameFn = nullptr;
};

} // namespace pictor::rhi
