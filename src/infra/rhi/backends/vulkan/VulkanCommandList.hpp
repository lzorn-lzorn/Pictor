// VulkanCommandList.hpp — 命令列表: 6 态机 / 录制期资源保活 / 双路径.

#pragma once
// vulkan_win32.h 会引入 windows.h, 其 max/min 宏会破坏 std::max 与
// std::numeric_limits::max; 必须在任何头文件之前定义 NOMINMAX.
#if defined(_WIN32) && !defined(NOMINMAX)
#    define NOMINMAX
#endif


#include <vulkan/vulkan_raii.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

#include "Rhi.hpp"
#include "VulkanConversions.hpp"

namespace pictor::rhi {

class VulkanDevice;
class VulkanQueue;

class VulkanCommandList final : public RCommandList {
public:
    VulkanCommandList(VulkanDevice *Device, const CommandListDescriptor &Desc);
    ~VulkanCommandList() override = default;

    [[nodiscard]] RDevice &getDevice() const noexcept override;
    [[nodiscard]] ECommandQueueType getQueueType() const noexcept override { return Desc.QueueType; }
    [[nodiscard]] ECommandListState getState() const noexcept override { return State; }
    [[nodiscard]] void *getNativeHandle() const noexcept override { return NativeHandle; }

    void begin() override;
    void end() override;
    void reset() override;

    void barriers(std::span<const GlobalBarrier> Global,
                  std::span<const BufferBarrier> Buffers,
                  std::span<const ImageBarrier> Images) override;
    [[nodiscard]] bool setEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) override;
    [[nodiscard]] bool resetEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) override;
    [[nodiscard]] bool waitEvents(std::span<const std::shared_ptr<REvent>> Events,
                                  EShaderStage SrcStage, EShaderStage DstStage,
                                  std::span<const GlobalBarrier> Global = {},
                                  std::span<const BufferBarrier> Buffers = {},
                                  std::span<const ImageBarrier> Images = {}) override;
    void beginRendering(const RenderingInfo &Info) override;
    void endRendering() override;

    void setViewports(std::span<const Viewport> Viewports) override;
    void setScissors(std::span<const RenderArea> Scissors) override;
    void setLineWidth(float Width) override;
    void setDepthBias(float Constant, float Clamp, float Slope) override;
    void setBlendConstants(const std::array<float, 4> &Constants) override;
    void setDepthBounds(float Min, float Max) override;
    void setStencilCompareMask(uint32_t Front, uint32_t Back) override;
    void setStencilWriteMask(uint32_t Front, uint32_t Back) override;
    void setStencilReference(uint32_t Front, uint32_t Back) override;
    [[nodiscard]] bool setCullMode(ECullMode Mode) override;
    [[nodiscard]] bool setFrontFace(EFrontFace Face) override;
    [[nodiscard]] bool setPrimitiveTopology(EPrimitiveTopology Topology) override;
    [[nodiscard]] bool setDepthTestEnable(bool Enable) override;
    [[nodiscard]] bool setDepthWriteEnable(bool Enable) override;
    [[nodiscard]] bool setDepthCompareOp(ECompareOp Op) override;
    [[nodiscard]] bool setStencilTestEnable(bool Enable) override;
    [[nodiscard]] bool setStencilOp(const StencilFaceState &Front, const StencilFaceState &Back) override;
    [[nodiscard]] bool setVertexInput(const VertexInputState &State) override;

    void pushConstants(const std::shared_ptr<RPipelineLayout> &Layout, EShaderStage Stages,
                       uint32_t Offset, std::span<const std::byte> Data) override;
    void bindPipeline(const std::shared_ptr<RPipeline> &Pipeline) override;
    void bindBindGroups(const std::shared_ptr<RPipelineLayout> &Layout, uint32_t FirstGroup,
                        std::span<const std::shared_ptr<RBindGroup>> Groups,
                        std::span<const uint32_t> DynamicOffsets = {}) override;
    void bindVertexBuffers(uint32_t FirstBinding, std::span<const VertexBufferBinding> Bindings) override;
    void bindIndexBuffer(const std::shared_ptr<RBuffer> &Buffer, DeviceSizeType Offset, EIndexFormat Format) override;

    void copyBuffer(const std::shared_ptr<RBuffer> &Src, const std::shared_ptr<RBuffer> &Dst,
                    std::span<const BufferCopyRegion> Regions) override;
    void copyBufferToImage(const std::shared_ptr<RBuffer> &Src, const std::shared_ptr<RImage> &Dst,
                           std::span<const BufferImageCopyRegion> Regions) override;
    void copyImageToBuffer(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RBuffer> &Dst,
                           std::span<const BufferImageCopyRegion> Regions) override;
    void copyImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                   std::span<const ImageCopyRegion> Regions) override;
    void blitImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                   std::span<const ImageBlitRegion> Regions, EFilterMode Filter = EFilterMode::Linear) override;
    void resolveImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                      std::span<const ImageResolveRegion> Regions) override;
    [[nodiscard]] bool fillBuffer(const std::shared_ptr<RBuffer> &Buffer, DeviceSizeType Offset,
                                  DeviceSizeType Size, uint32_t Value) override;
    void clearColorImage(const std::shared_ptr<RImage> &Image, const ClearColorValue &Color,
                         std::span<const ImageSubresourceRange> Ranges) override;
    void clearDepthStencilImage(const std::shared_ptr<RImage> &Image, const ClearDepthStencilValue &Value,
                                std::span<const ImageSubresourceRange> Ranges) override;

    void draw(uint32_t VertexCount, uint32_t InstanceCount = 1,
              uint32_t FirstVertex = 0, uint32_t FirstInstance = 0) override;
    void drawIndexed(uint32_t IndexCount, uint32_t InstanceCount = 1,
                     uint32_t FirstIndex = 0, int32_t VertexOffset = 0,
                     uint32_t FirstInstance = 0) override;
    void drawIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) override;
    void drawIndexedIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) override;
    void dispatch(uint32_t X, uint32_t Y, uint32_t Z) override;
    void dispatchIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) override;
    void drawMeshTasks(uint32_t GroupCountX, uint32_t GroupCountY, uint32_t GroupCountZ) override;

    void resetQueries(const std::shared_ptr<RQueryPool> &Pool, uint32_t First, uint32_t Count) override;
    void beginQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) override;
    void endQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) override;
    void writeTimestamp(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) override;
    [[nodiscard]] bool copyQueryResults(const std::shared_ptr<RQueryPool> &Pool, uint32_t First, uint32_t Count,
                                        const std::shared_ptr<RBuffer> &Dst, DeviceSizeType Offset,
                                        DeviceSizeType Stride) override;

    [[nodiscard]] bool buildAccelerationStructures(std::span<const AccelerationStructureDescriptor> Builds) override;
    [[nodiscard]] bool traceRays(const TraceRaysDescriptor &Desc) override;

    void beginDebugLabel(std::string_view Name, const std::array<float, 4> &Color = {}) override;
    void insertDebugLabel(std::string_view Name, const std::array<float, 4> &Color = {}) override;
    void endDebugLabel() override;
    void executeSecondary(std::span<const std::shared_ptr<RCommandList>> Lists) override;

    // ---- 内部(队列驱动状态闭环) ----
    void markSubmitted() noexcept;
    void markComplete() noexcept;
    [[nodiscard]] ECommandListLevel getLevel() const noexcept { return Desc.Level; }
    [[nodiscard]] vk::CommandBuffer vkCommandBuffer() const noexcept { return *Handle; }

private:
    struct Retained final {
        std::unordered_set<const void *> Seen;
        std::vector<std::shared_ptr<void>> Resources;

        // 每个资源每列表只保留一次(第一次 = 一次原子 inc, 重复绑定零原子)
        void retain(const std::shared_ptr<void> &Resource) {
            if (Resource && Seen.insert(Resource.get()).second) {
                Resources.push_back(Resource);
            }
        }
        void clear() noexcept {
            Seen.clear();
            Resources.clear();
        }
    };

    void requireRecording(const char *Operation) const;
    void requireInsideRendering(const char *Operation) const;
    void requireOutsideRendering(const char *Operation) const;
    void barriersLegacy(std::span<const GlobalBarrier>, std::span<const BufferBarrier>, std::span<const ImageBarrier>);
    void barriers2(std::span<const GlobalBarrier>, std::span<const BufferBarrier>, std::span<const ImageBarrier>);
    void beginRenderingLegacy(const RenderingInfo &Info);
    void beginRenderingDynamic(const RenderingInfo &Info);

    VulkanDevice *Device = nullptr;
    CommandListDescriptor Desc;
    ECommandListState State{ECommandListState::Initial};
    bool InsideRendering = false;
    bool RenderingAllowsSecondary = false;   // 本渲染实例是否声明二级内容(评审修复契约)
    vk::PipelineBindPoint BoundPoint{vk::PipelineBindPoint::eGraphics};
    std::shared_ptr<RPipeline> BoundGraphicsPipeline;
    RenderingSignature ActiveSignature{};
    vk::raii::CommandPool Pool{nullptr};
    vk::raii::CommandBuffer Handle{nullptr};
    std::optional<vk::raii::Framebuffer> ActiveFramebuffer;   // 存活至下次 begin/reset(池重置后销毁)
    Retained Retained;
    std::vector<std::shared_ptr<VulkanCommandList>> ExecutedSecondaries;
    void *NativeHandle = nullptr;
};

} // namespace pictor::rhi
