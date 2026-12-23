// VulkanCommandList.cpp — 命令列表录制: 6 态机 / 裸指针热路径 / 双路径渲染与屏障.

#include "VulkanCommandList.hpp"
#include "VulkanDevice.hpp"
#include "VulkanSync.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace pictor::rhi {

namespace {

[[nodiscard]] VulkanBuffer *vkBuf(const std::shared_ptr<RBuffer> &B) { return static_cast<VulkanBuffer *>(B.get()); }
[[nodiscard]] VulkanImage *vkImg(const std::shared_ptr<RImage> &I) { return static_cast<VulkanImage *>(I.get()); }
[[nodiscard]] VulkanImageView *vkView(const std::shared_ptr<RImageView> &V) { return static_cast<VulkanImageView *>(V.get()); }
[[nodiscard]] VulkanPipeline *vkPipe(const std::shared_ptr<RPipeline> &P) { return static_cast<VulkanPipeline *>(P.get()); }
[[nodiscard]] VulkanQueryPool *vkPool(const std::shared_ptr<RQueryPool> &P) { return static_cast<VulkanQueryPool *>(P.get()); }
[[nodiscard]] VulkanEvent *vkEvt(const std::shared_ptr<REvent> &E) { return static_cast<VulkanEvent *>(E.get()); }

[[nodiscard]] vk::ImageSubresourceRange toVkSubresourceRange(const ImageSubresourceRange &R) {
    return vk::ImageSubresourceRange{ toVkImageAspect(R.Aspect), R.BaseMip, R.MipCount, R.BaseLayer, R.LayerCount };
}

[[nodiscard]] vk::BufferImageCopy toVkBufferImageCopy(const BufferImageCopyRegion &R) {
    return vk::BufferImageCopy{ R.BufferOffset, R.BufferRowLength, R.BufferImageHeight,
                                vk::ImageSubresourceLayers{ toVkImageAspect(R.Image.Aspect), R.Image.BaseMip,
                                                            R.Image.BaseLayer, R.Image.LayerCount },
                                vk::Offset3D{ R.ImageOffset.X, R.ImageOffset.Y, R.ImageOffset.Z },
                                vk::Extent3D{ R.ImageExtent.Width, R.ImageExtent.Height, R.ImageExtent.Depth } };
}

// sync2 状态映射(与 mapResourceState 同语义)
struct State2 {
    vk::AccessFlags2 Access{};
    vk::PipelineStageFlags2 Stage{};
    vk::ImageLayout Layout{vk::ImageLayout::eUndefined};
};

[[nodiscard]] State2 mapResourceState2(EResourceState State, bool ReadOnlyDepthLayout = false) noexcept {
    const auto S = mapResourceState(State, ReadOnlyDepthLayout);
    State2 Out;
    Out.Access = vk::AccessFlags2{ static_cast<uint32_t>(S.Access) };
    Out.Stage = vk::PipelineStageFlags2{ static_cast<uint32_t>(S.Stage) };
    Out.Layout = S.Layout;
    return Out;
}

[[nodiscard]] vk::Format effectiveViewFormat(const VulkanImageView *V) noexcept {
    if (V->getDescriptor().Format != EFormat::Undefined) {
        return toVkFormat(V->getDescriptor().Format);
    }
    return toVkFormat(vkImg(V->getImage())->getDescriptor().Format);
}

} // namespace

VulkanCommandList::VulkanCommandList(VulkanDevice *InDevice, const CommandListDescriptor &InDesc)
    : Device(InDevice), Desc(InDesc) {
    vk::CommandPoolCreateInfo PoolInfo(vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
                                       Device->queueFamily(Desc.QueueType));
    Pool = Device->handle().createCommandPool(PoolInfo);
    vk::raii::CommandBuffers Buffers = Device->handle().allocateCommandBuffers(
        { *Pool, Desc.Level == ECommandListLevel::Secondary ? vk::CommandBufferLevel::eSecondary
                                                            : vk::CommandBufferLevel::ePrimary, 1 });
    Handle = std::move(Buffers.front());
    NativeHandle = toVoidHandle(static_cast<VkCommandBuffer>(*Handle));
}

RDevice &VulkanCommandList::getDevice() const noexcept {
    return *Device;
}

void VulkanCommandList::requireRecording(const char *Operation) const {
    if (State != ECommandListState::Recording) {
        throw std::logic_error(std::string(Operation) + ": 列表未处于 Recording 状态");
    }
}

void VulkanCommandList::requireInsideRendering(const char *Operation) const {
    if (!InsideRendering) {
        throw std::logic_error(std::string(Operation) + ": 必须在 beginRendering/endRendering 内调用");
    }
}

void VulkanCommandList::requireOutsideRendering(const char *Operation) const {
    if (InsideRendering) {
        throw std::logic_error(std::string(Operation) + ": 渲染通道未闭合");
    }
}

// ---------------------------------------------------------------------------
// 生命周期(6 态机)
// ---------------------------------------------------------------------------

void VulkanCommandList::begin() {
    if (State == ECommandListState::Recording) {
        throw std::logic_error("begin: 列表已在录制中");
    }
    Pool.reset();                 // 每列表独立池: 整池重置并释放旧指令内存
    ActiveFramebuffer.reset();    // 命令缓冲已重置, 帧缓冲引用解除后销毁合法
    Retained.clear();
    ExecutedSecondaries.clear();
    InsideRendering = false;
    BoundPoint = vk::PipelineBindPoint::eGraphics;
    BoundGraphicsPipeline.reset();

    vk::CommandBufferBeginInfo Info{};
    if (Desc.Level == ECommandListLevel::Secondary) {
        Info.setFlags(vk::CommandBufferUsageFlagBits::eOneTimeSubmit |
                      vk::CommandBufferUsageFlagBits::eRenderPassContinue);
        if (!Desc.Inheritance) {
            throw std::runtime_error("begin: 二级命令列表必须提供 Inheritance");
        }
        vk::CommandBufferInheritanceInfo Inheritance{};
        if (Device->capabilities().DynamicRendering) {
            // 评审修复: 动态渲染路径下 renderPass 必须为空、经 pNext 提供
            // VkCommandBufferInheritanceRenderingInfo(颜色/深度/模板格式 +
            // 采样数)。此前用真实 RenderPass 作继承, 主列表却走
            // vkCmdBeginRendering → executeSecondary 违反
            // VUID-vkCmdExecuteCommands-commandBuffer-06019/06024。
            // 注: 按系统 vulkan.hpp 头的位置构造签名赋值(无 setter 生成)。
            std::vector<vk::Format> ColorFormats;
            ColorFormats.reserve(Desc.Inheritance->Signature.ColorAttachmentCount);
            for (uint32_t I = 0; I < Desc.Inheritance->Signature.ColorAttachmentCount; ++I) {
                ColorFormats.push_back(toVkFormat(Desc.Inheritance->Signature.ColorFormats[I]));
            }
            vk::CommandBufferInheritanceRenderingInfo RenderingInheritance{
                vk::RenderingFlags{},
                0,
                static_cast<uint32_t>(ColorFormats.size()),
                ColorFormats.empty() ? nullptr : ColorFormats.data(),
                toVkFormat(Desc.Inheritance->Signature.DepthFormat),
                toVkFormat(Desc.Inheritance->Signature.StencilFormat),
                toVkSampleCount(Desc.Inheritance->Signature.Samples),
            };
            Inheritance = vk::CommandBufferInheritanceInfo(nullptr, 0, {}, {}, {}, {},
                                                           &RenderingInheritance);
        } else {
            const vk::RenderPass RenderPass = Device->getRenderPassForSignature(Desc.Inheritance->Signature);
            Inheritance = vk::CommandBufferInheritanceInfo(RenderPass, Desc.Inheritance->SubpassIndex);
        }
        Info.setPInheritanceInfo(&Inheritance);
    } else {
        Info.setFlags(vk::CommandBufferUsageFlagBits::eOneTimeSubmit);
    }
    Handle.begin(Info);
    State = ECommandListState::Recording;
}

void VulkanCommandList::end() {
    requireRecording("end");
    requireOutsideRendering("end");
    Handle.end();
    State = ECommandListState::Executable;
}

void VulkanCommandList::reset() {
    if (State != ECommandListState::Initial && State != ECommandListState::Invalid) {
        Pool.reset();
    }
    ActiveFramebuffer.reset();
    Retained.clear();
    ExecutedSecondaries.clear();
    InsideRendering = false;
    BoundGraphicsPipeline.reset();
    State = ECommandListState::Initial;
}

void VulkanCommandList::markSubmitted() noexcept {
    if (State == ECommandListState::Executable) {
        State = ECommandListState::Pending;
        for (auto &Secondary : ExecutedSecondaries) {
            Secondary->markSubmitted();
        }
    }
}

void VulkanCommandList::markComplete() noexcept {
    if (State != ECommandListState::Pending) {
        return;
    }
    // OneTimeSubmit 列表不可复用, 其余回到 Executable
    State = ECommandListState::Executable;
    for (auto &Secondary : ExecutedSecondaries) {
        Secondary->markComplete();
    }
}

// ---------------------------------------------------------------------------
// 屏障(双路径: sync2 优先, 1.0 回退)
// ---------------------------------------------------------------------------

void VulkanCommandList::barriers(std::span<const GlobalBarrier> Global,
                                 std::span<const BufferBarrier> Buffers,
                                 std::span<const ImageBarrier> Images) {
    requireRecording("barriers");
    // 录制期保活(每资源每列表一次)
    for (const auto &B : Buffers) {
        Retained.retain(B.Buffer);
    }
    for (const auto &I : Images) {
        Retained.retain(I.Image);
    }
    if (Device->capabilities().Synchronization2) {
        barriers2(Global, Buffers, Images);
    } else {
        barriersLegacy(Global, Buffers, Images);
    }
}

void VulkanCommandList::barriersLegacy(std::span<const GlobalBarrier> Global,
                                       std::span<const BufferBarrier> Buffers,
                                       std::span<const ImageBarrier> Images) {
    std::vector<vk::MemoryBarrier> MemBars;
    std::vector<vk::BufferMemoryBarrier> BufBars;
    std::vector<vk::ImageMemoryBarrier> ImgBars;
    vk::PipelineStageFlags SrcStage{}, DstStage{};
    // 深度只读布局能力(maintenance2/1.1)决定 DepthStencilRead 的布局选择
    const bool ReadOnlyDepth = Device->capabilities().DepthStencilReadOnlyLayout;
    for (const auto &G : Global) {
        const auto S = mapResourceState(G.Before, ReadOnlyDepth);
        const auto D = mapResourceState(G.After, ReadOnlyDepth);
        MemBars.push_back({ S.Access, D.Access });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    for (const auto &B : Buffers) {
        const auto S = mapResourceState(B.Before, ReadOnlyDepth);
        const auto D = mapResourceState(B.After, ReadOnlyDepth);
        BufBars.push_back({ S.Access, D.Access,
                            B.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            B.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkBuf(B.Buffer)->vkBuffer(), B.Offset, B.Size == 0 ? VK_WHOLE_SIZE : B.Size });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    for (const auto &I : Images) {
        const auto S = mapResourceState(I.Before, ReadOnlyDepth);
        const auto D = mapResourceState(I.After, ReadOnlyDepth);
        ImgBars.push_back({ S.Access, D.Access, S.Layout, D.Layout,
                            I.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            I.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkImg(I.Image)->vkImage(), toVkSubresourceRange(I.Range) });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    if (MemBars.empty() && BufBars.empty() && ImgBars.empty()) {
        return;
    }
    // 同 barriers2: 剔除未启用特性对应的阶段位(legacy 聚合掩码)
    const auto& F2 = Device->getFeatures();
    if (!F2.GeometryShader) {
        SrcStage &= ~vk::PipelineStageFlagBits::eGeometryShader;
        DstStage &= ~vk::PipelineStageFlagBits::eGeometryShader;
    }
    if (!F2.TessellationShader) {
        SrcStage &= ~vk::PipelineStageFlagBits::eTessellationControlShader;
        SrcStage &= ~vk::PipelineStageFlagBits::eTessellationEvaluationShader;
        DstStage &= ~vk::PipelineStageFlagBits::eTessellationControlShader;
        DstStage &= ~vk::PipelineStageFlagBits::eTessellationEvaluationShader;
    }
    Handle.pipelineBarrier(SrcStage, DstStage, {}, MemBars, BufBars, ImgBars);
}

void VulkanCommandList::barriers2(std::span<const GlobalBarrier> Global,
                                  std::span<const BufferBarrier> Buffers,
                                  std::span<const ImageBarrier> Images) {
    std::vector<vk::MemoryBarrier2> MemBars;
    std::vector<vk::BufferMemoryBarrier2> BufBars;
    std::vector<vk::ImageMemoryBarrier2> ImgBars;
    vk::PipelineStageFlags2 SrcStage{}, DstStage{};
    // 深度只读布局能力(maintenance2/1.1)决定 DepthStencilRead 的布局选择
    const bool ReadOnlyDepth = Device->capabilities().DepthStencilReadOnlyLayout;
    for (const auto &G : Global) {
        const auto S = mapResourceState2(G.Before, ReadOnlyDepth);
        const auto D = mapResourceState2(G.After, ReadOnlyDepth);
        MemBars.push_back({ S.Stage, S.Access, D.Stage, D.Access });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    for (const auto &B : Buffers) {
        const auto S = mapResourceState2(B.Before, ReadOnlyDepth);
        const auto D = mapResourceState2(B.After, ReadOnlyDepth);
        BufBars.push_back({ S.Stage, S.Access, D.Stage, D.Access,
                            B.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            B.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkBuf(B.Buffer)->vkBuffer(), B.Offset, B.Size == 0 ? VK_WHOLE_SIZE : B.Size });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    for (const auto &I : Images) {
        const auto S = mapResourceState2(I.Before, ReadOnlyDepth);
        const auto D = mapResourceState2(I.After, ReadOnlyDepth);
        ImgBars.push_back({ S.Stage, S.Access, D.Stage, D.Access, S.Layout, D.Layout,
                            I.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            I.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkImg(I.Image)->vkImage(), toVkSubresourceRange(I.Range) });
        SrcStage |= S.Stage;
        DstStage |= D.Stage;
    }
    // 未启用的可选着色器阶段(几何/曲面细分)必须从屏障阶段掩码剔除:
    // 特性未启用时包含它们违反 VUID-Vk*Barrier*StageMask-03929 类校验
    // (如 "dstStageMask includes GEOMETRY_SHADER_BIT when geometryShader
    //  feature is not enabled"), 且语义上无几何/细分管线时这些阶段本就为空。
    auto MaskStages2 = [&](vk::PipelineStageFlags2 Stages) {
        const auto& F = Device->getFeatures();
        vk::PipelineStageFlags2 M = Stages;
        if (!F.GeometryShader) {
            M &= ~vk::PipelineStageFlagBits2::eGeometryShader;
        }
        if (!F.TessellationShader) {
            M &= ~vk::PipelineStageFlagBits2::eTessellationControlShader;
            M &= ~vk::PipelineStageFlagBits2::eTessellationEvaluationShader;
        }
        return M;
    };
    if (MemBars.empty() && BufBars.empty() && ImgBars.empty()) {
        return;
    }
    for (auto& B : MemBars) {
        B.srcStageMask = MaskStages2(B.srcStageMask);
        B.dstStageMask = MaskStages2(B.dstStageMask);
    }
    for (auto& B : BufBars) {
        B.srcStageMask = MaskStages2(B.srcStageMask);
        B.dstStageMask = MaskStages2(B.dstStageMask);
    }
    for (auto& B : ImgBars) {
        B.srcStageMask = MaskStages2(B.srcStageMask);
        B.dstStageMask = MaskStages2(B.dstStageMask);
    }
    vk::DependencyInfo Dependency({}, MemBars, BufBars, ImgBars);
    Handle.pipelineBarrier2(Dependency);
}

bool VulkanCommandList::setEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) {
    if (!Device->capabilities().Events) return false;
    requireRecording("setEvent");
    Retained.retain(Event);
    Handle.setEvent(vkEvt(Event)->vkEvent(), toVkPipelineStages(Stage));
    return true;
}

bool VulkanCommandList::resetEvent(const std::shared_ptr<REvent> &Event, EShaderStage Stage) {
    if (!Device->capabilities().Events) return false;
    requireRecording("resetEvent");
    Retained.retain(Event);
    Handle.resetEvent(vkEvt(Event)->vkEvent(), toVkPipelineStages(Stage));
    return true;
}

bool VulkanCommandList::waitEvents(std::span<const std::shared_ptr<REvent>> Events,
                                   EShaderStage SrcStage, EShaderStage DstStage,
                                   std::span<const GlobalBarrier> Global,
                                   std::span<const BufferBarrier> Buffers,
                                   std::span<const ImageBarrier> Images) {
    if (!Device->capabilities().Events) return false;
    requireRecording("waitEvents");
    std::vector<vk::Event> RawEvents;
    for (const auto &E : Events) {
        RawEvents.push_back(vkEvt(E)->vkEvent());
        Retained.retain(E);
    }
    std::vector<vk::MemoryBarrier> MemBars;
    std::vector<vk::BufferMemoryBarrier> BufBars;
    std::vector<vk::ImageMemoryBarrier> ImgBars;
    for (const auto &G : Global) {
        MemBars.push_back({ mapResourceState(G.Before).Access, mapResourceState(G.After).Access });
    }
    for (const auto &B : Buffers) {
        const auto S = mapResourceState(B.Before);
        const auto D = mapResourceState(B.After);
        BufBars.push_back({ S.Access, D.Access, B.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            B.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkBuf(B.Buffer)->vkBuffer(), B.Offset, B.Size == 0 ? VK_WHOLE_SIZE : B.Size });
        Retained.retain(B.Buffer);
    }
    for (const auto &I : Images) {
        const auto S = mapResourceState(I.Before);
        const auto D = mapResourceState(I.After);
        ImgBars.push_back({ S.Access, D.Access, S.Layout, D.Layout,
                            I.SourceQueueFamily.value_or(QueueFamilyIgnored),
                            I.DestinationQueueFamily.value_or(QueueFamilyIgnored),
                            vkImg(I.Image)->vkImage(), toVkSubresourceRange(I.Range) });
        Retained.retain(I.Image);
    }
    Handle.waitEvents(RawEvents, toVkPipelineStages(SrcStage), toVkPipelineStages(DstStage),
                      MemBars, BufBars, ImgBars);
    return true;
}

// ---------------------------------------------------------------------------
// 渲染通道(动态渲染优先, 1.0 回退)
// ---------------------------------------------------------------------------

void VulkanCommandList::beginRendering(const RenderingInfo &Info) {
    requireRecording("beginRendering");
    requireOutsideRendering("beginRendering");
    if (Info.Colors.empty() && !Info.DepthStencil) {
        throw std::logic_error("beginRendering: 没有任何附件");
    }
    for (const auto &C : Info.Colors) {
        Retained.retain(C.View);
        if (C.ResolveView) {
            Retained.retain(C.ResolveView);
        }
    }
    if (Info.DepthStencil && Info.DepthStencil->View) {
        Retained.retain(Info.DepthStencil->View);
    }
    ActiveSignature = RenderingSignature{};
    for (const auto &C : Info.Colors) {
        // 评审修复: 签名取"视图解析后格式"(视图覆盖格式可能异于图像格式;
        // 视图描述 Format=Undefined 时继承图像格式), 且补记模板/采样数 ——
        // 此前仅记颜色/深度图像格式, bindPipeline 校验面失配。
        auto const* View = vkView(C.View);
        EFormat const ViewFormat = View->getDescriptor().Format;
        EFormat const ImageFormat =
            static_cast<const VulkanImage *>(View->getImage().get())->getDescriptor().Format;
        ActiveSignature.ColorFormats[ActiveSignature.ColorAttachmentCount] =
            ViewFormat != EFormat::Undefined ? ViewFormat : ImageFormat;
        if (ActiveSignature.ColorAttachmentCount == 0) {
            ActiveSignature.Samples =
                static_cast<const VulkanImage *>(View->getImage().get())->getDescriptor().Samples;
        }
        ++ActiveSignature.ColorAttachmentCount;
    }
    if (Info.DepthStencil && Info.DepthStencil->View) {
        auto const* View = vkView(Info.DepthStencil->View);
        EFormat const ViewFormat = View->getDescriptor().Format;
        EFormat const ImageFormat =
            static_cast<const VulkanImage *>(View->getImage().get())->getDescriptor().Format;
        EFormat const Resolved = ViewFormat != EFormat::Undefined ? ViewFormat : ImageFormat;
        ActiveSignature.DepthFormat = Resolved;
        // 模板格式: 仅当深度视图带 Stencil aspect 或深度格式本身含模板分量时
        // 记入(与管线签名一致, 否则留 Undefined)。
        const bool HasStencilAspect =
            View->getDescriptor().Aspect == EImageAspect::Stencil ||
            View->getDescriptor().Aspect == EImageAspect::DepthStencil;
        if (HasStencilAspect || isStencilFormat(Resolved)) {
            ActiveSignature.StencilFormat = Resolved;
        }
        ActiveSignature.Samples =
            static_cast<const VulkanImage *>(View->getImage().get())->getDescriptor().Samples;
    }

    if (Device->capabilities().DynamicRendering) {
        beginRenderingDynamic(Info);
    } else {
        beginRenderingLegacy(Info);
    }
    // 评审修复契约: 记录本渲染实例是否允许二级内容(executeSecondary 校验)。
    RenderingAllowsSecondary = Info.AllowSecondaryContents;
    InsideRendering = true;
}

void VulkanCommandList::beginRenderingDynamic(const RenderingInfo &Info) {
    std::vector<vk::RenderingAttachmentInfo> Colors;
    Colors.reserve(Info.Colors.size());
    uint32_t Width = Info.Area.Width, Height = Info.Area.Height, Layers = Info.LayerCount;
    for (const auto &C : Info.Colors) {
        const auto *View = vkView(C.View);
        Layers = std::max(Layers, View->getDescriptor().LayerCount);
        Colors.push_back(vk::RenderingAttachmentInfo(
            View->vkImageView(), vk::ImageLayout::eColorAttachmentOptimal,
            vk::ResolveModeFlagBits::eNone,
            C.ResolveView ? vkView(C.ResolveView)->vkImageView() : vk::ImageView{},
            C.ResolveView ? vk::ImageLayout::eColorAttachmentOptimal : vk::ImageLayout::eUndefined,
            toVkLoadOp(C.LoadOp), toVkStoreOp(C.StoreOp),
            vk::ClearValue{ vk::ClearColorValue{ std::array<float, 4>{ C.ClearValue.R, C.ClearValue.G,
                                                                       C.ClearValue.B, C.ClearValue.A } } }));
    }
    vk::RenderingAttachmentInfo DepthAttachment{};
    vk::RenderingAttachmentInfo StencilAttachment{};
    if (Info.DepthStencil && Info.DepthStencil->View) {
        const auto *View = vkView(Info.DepthStencil->View);
        Layers = std::max(Layers, View->getDescriptor().LayerCount);
        const auto &DS = *Info.DepthStencil;
        DepthAttachment = vk::RenderingAttachmentInfo(
            View->vkImageView(), vk::ImageLayout::eDepthStencilAttachmentOptimal,
            vk::ResolveModeFlagBits::eNone, vk::ImageView{}, vk::ImageLayout::eUndefined,
            toVkLoadOp(DS.Depth.LoadOp), toVkStoreOp(DS.Depth.StoreOp),
            vk::ClearValue{ vk::ClearDepthStencilValue{ DS.ClearValue.Depth, DS.ClearValue.Stencil } });
    }
    vk::RenderingInfo Rendering({}, vk::Rect2D{ { Info.Area.X, Info.Area.Y }, { Width, Height } },
                                Layers, 0, Colors, DepthAttachment.imageView ? &DepthAttachment : nullptr,
                                StencilAttachment.imageView ? &StencilAttachment : nullptr);
    // 评审修复(二级列表动态渲染契约): 仅当调用方声明 AllowSecondaryContents
    // 才置 SECONDARY_COMMAND_BUFFERS 位 —— 恒置位会使内联 vkCmdDraw 违反
    // VUID-vkCmdDraw-flags-10582(缺 INLINE 位), 而 INLINE 位需要嵌套命令
    // 缓冲扩展(本 RHI 未启用)。默认 0 = 纯内联, 与历史行为一致。
    if (Info.AllowSecondaryContents) {
        Rendering.setFlags(vk::RenderingFlagBits::eContentsSecondaryCommandBuffers);
    }
    Handle.beginRendering(Rendering);
}

void VulkanCommandList::beginRenderingLegacy(const RenderingInfo &Info) {
    const vk::RenderPass RenderPass = Device->getRenderPass(Info);
    std::vector<vk::ImageView> Views;
    std::vector<vk::ClearValue> Clears;
    uint32_t Width = Info.Area.Width, Height = Info.Area.Height, Layers = Info.LayerCount;
    for (const auto &C : Info.Colors) {
        const auto *View = vkView(C.View);
        Views.push_back(View->vkImageView());
        if (C.ResolveView) {
            Views.push_back(vkView(C.ResolveView)->vkImageView());
        }
        Layers = std::max(Layers, View->getDescriptor().LayerCount);
        Clears.emplace_back(vk::ClearColorValue{ std::array<float, 4>{ C.ClearValue.R, C.ClearValue.G,
                                                                       C.ClearValue.B, C.ClearValue.A } });
    }
    if (Info.DepthStencil && Info.DepthStencil->View) {
        const auto *View = vkView(Info.DepthStencil->View);
        Views.push_back(View->vkImageView());
        Layers = std::max(Layers, View->getDescriptor().LayerCount);
        Clears.emplace_back(vk::ClearDepthStencilValue{ Info.DepthStencil->ClearValue.Depth,
                                                        Info.DepthStencil->ClearValue.Stencil });
    }
    const uint32_t FBWidth = static_cast<uint32_t>(Info.Area.X) + Width;
    const uint32_t FBHeight = static_cast<uint32_t>(Info.Area.Y) + Height;
    ActiveFramebuffer.emplace(Device->createFramebuffer(RenderPass, Views, FBWidth, FBHeight, Layers));
    vk::RenderPassBeginInfo Begin(RenderPass, *ActiveFramebuffer,
                                  vk::Rect2D{ { Info.Area.X, Info.Area.Y }, { Width, Height } }, Clears);
    Handle.beginRenderPass(Begin, vk::SubpassContents::eInline);
}

void VulkanCommandList::endRendering() {
    requireRecording("endRendering");
    requireInsideRendering("endRendering");
    if (Device->capabilities().DynamicRendering) {
        Handle.endRendering();
    } else {
        Handle.endRenderPass();
    }
    InsideRendering = false;
    BoundGraphicsPipeline.reset();   // 清除绑定, 防止跨 pass 残留
}

// ---------------------------------------------------------------------------
// 动态状态
// ---------------------------------------------------------------------------

void VulkanCommandList::setViewports(std::span<const Viewport> Viewports) {
    requireRecording("setViewports");
    std::vector<vk::Viewport> Raw;
    Raw.reserve(Viewports.size());
    for (const auto &V : Viewports) {
        Raw.push_back({ V.X, V.Y, V.Width, V.Height, V.MinDepth, V.MaxDepth });
    }
    Handle.setViewport(0, Raw);
}

void VulkanCommandList::setScissors(std::span<const RenderArea> Scissors) {
    requireRecording("setScissors");
    std::vector<vk::Rect2D> Raw;
    Raw.reserve(Scissors.size());
    for (const auto &S : Scissors) {
        Raw.push_back({ { S.X, S.Y }, { S.Width, S.Height } });
    }
    Handle.setScissor(0, Raw);
}

void VulkanCommandList::setLineWidth(float Width) {
    requireRecording("setLineWidth");
    Handle.setLineWidth(Width);
}

void VulkanCommandList::setDepthBias(float Constant, float Clamp, float Slope) {
    requireRecording("setDepthBias");
    Handle.setDepthBias(Constant, Clamp, Slope);
}

void VulkanCommandList::setBlendConstants(const std::array<float, 4> &Constants) {
    requireRecording("setBlendConstants");
    Handle.setBlendConstants(Constants.data());
}

void VulkanCommandList::setDepthBounds(float Min, float Max) {
    requireRecording("setDepthBounds");
    Handle.setDepthBounds(Min, Max);
}

void VulkanCommandList::setStencilCompareMask(uint32_t Front, uint32_t Back) {
    requireRecording("setStencilCompareMask");
    // 评审修复: Back 参数此前被静默丢弃。1.0 设备仅支持 FRONT_AND_BACK(双面
    // 同值, 取 Front); 1.1+ 逐面下发。
    if (Device->context()->FeatureSet.getDeviceApiVersion() >= VK_API_VERSION_1_1) {
        Handle.setStencilCompareMask(vk::StencilFaceFlagBits::eFront, Front);
        Handle.setStencilCompareMask(vk::StencilFaceFlagBits::eBack, Back);
    } else {
        Handle.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack, Front);
    }
}

void VulkanCommandList::setStencilWriteMask(uint32_t Front, uint32_t Back) {
    requireRecording("setStencilWriteMask");
    // 评审修复: 同上, Back 参数此前被静默丢弃。
    if (Device->context()->FeatureSet.getDeviceApiVersion() >= VK_API_VERSION_1_1) {
        Handle.setStencilWriteMask(vk::StencilFaceFlagBits::eFront, Front);
        Handle.setStencilWriteMask(vk::StencilFaceFlagBits::eBack, Back);
    } else {
        Handle.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack, Front);
    }
}

void VulkanCommandList::setStencilReference(uint32_t Front, uint32_t Back) {
    requireRecording("setStencilReference");
    // 评审修复: 同上, Back 参数此前被静默丢弃。
    if (Device->context()->FeatureSet.getDeviceApiVersion() >= VK_API_VERSION_1_1) {
        Handle.setStencilReference(vk::StencilFaceFlagBits::eFront, Front);
        Handle.setStencilReference(vk::StencilFaceFlagBits::eBack, Back);
    } else {
        Handle.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, Front);
    }
}

// ---- 扩展动态状态(特性门控) ----

bool VulkanCommandList::setCullMode(ECullMode Mode) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setCullMode");
    Handle.setCullMode(toVkCullMode(Mode));
    return true;
}

bool VulkanCommandList::setFrontFace(EFrontFace Face) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setFrontFace");
    Handle.setFrontFace(toVkFrontFace(Face));
    return true;
}

bool VulkanCommandList::setPrimitiveTopology(EPrimitiveTopology Topology) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    if (Topology == EPrimitiveTopology::TriangleFan) return false;
    requireRecording("setPrimitiveTopology");
    Handle.setPrimitiveTopologyEXT(toVkTopology(Topology));
    return true;
}

bool VulkanCommandList::setDepthTestEnable(bool Enable) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setDepthTestEnable");
    Handle.setDepthTestEnable(Enable);
    return true;
}

bool VulkanCommandList::setDepthWriteEnable(bool Enable) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setDepthWriteEnable");
    Handle.setDepthWriteEnable(Enable);
    return true;
}

bool VulkanCommandList::setDepthCompareOp(ECompareOp Op) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setDepthCompareOp");
    Handle.setDepthCompareOp(toVkCompareOp(Op));
    return true;
}

bool VulkanCommandList::setStencilTestEnable(bool Enable) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setStencilTestEnable");
    Handle.setStencilTestEnable(Enable);
    return true;
}

bool VulkanCommandList::setStencilOp(const StencilFaceState &Front, const StencilFaceState &Back) {
    if (!Device->capabilities().ExtendedDynamicState) return false;
    requireRecording("setStencilOp");
    auto Face = [](const StencilFaceState &F) {
        return vk::StencilOpState{ toVkStencilOp(F.Fail), toVkStencilOp(F.Pass), toVkStencilOp(F.DepthFail),
                                   toVkCompareOp(F.Compare), F.CompareMask, F.WriteMask, F.Reference };
    };
    const auto FrontState = Face(Front);
    const auto BackState = Face(Back);
    Handle.setStencilOp(vk::StencilFaceFlagBits::eFront, FrontState.failOp, FrontState.passOp,
                        FrontState.depthFailOp, FrontState.compareOp);
    Handle.setStencilOp(vk::StencilFaceFlagBits::eBack, BackState.failOp, BackState.passOp,
                        BackState.depthFailOp, BackState.compareOp);
    return true;
}

bool VulkanCommandList::setVertexInput(const VertexInputState &State) {
    if (!Device->capabilities().VertexInputDynamicState) return false;
    requireRecording("setVertexInput");
    std::vector<vk::VertexInputBindingDescription2EXT> Bindings;
    std::vector<vk::VertexInputAttributeDescription2EXT> Attributes;
    Bindings.reserve(State.Buffers.size());
    for (const auto &B : State.Buffers) {
        Bindings.emplace_back(B.Binding, B.Stride, toVkVertexInputRate(B.Rate), 1);
    }
    Attributes.reserve(State.Attributes.size());
    for (const auto &A : State.Attributes) {
        Attributes.emplace_back(A.Location, A.Binding, toVkVertexFormat(A.Format), A.Offset);
    }
    Handle.setVertexInputEXT(Bindings, Attributes);
    return true;
}

// ---------------------------------------------------------------------------
// 绑定(裸指针热路径: 每列表每资源仅一次引用计数)
// ---------------------------------------------------------------------------

void VulkanCommandList::pushConstants(const std::shared_ptr<RPipelineLayout> &Layout, EShaderStage Stages,
                                      uint32_t Offset, std::span<const std::byte> Data) {
    requireRecording("pushConstants");
    Retained.retain(Layout);
    auto *L = static_cast<VulkanPipelineLayout *>(Layout.get());
    Handle.pushConstants(L->vkLayout(), toVkShaderStages(Stages), Offset,
                         vk::ArrayProxy<const uint8_t>(static_cast<uint32_t>(Data.size()),
                                                       reinterpret_cast<const uint8_t *>(Data.data())));
}

void VulkanCommandList::bindPipeline(const std::shared_ptr<RPipeline> &Pipeline) {
    requireRecording("bindPipeline");
    auto *P = vkPipe(Pipeline);
    if (P->getType() == EPipelineType::Graphics) {
        requireInsideRendering("bindPipeline(图形)");
        // 管线↔当前 pass 兼容性校验(附件格式/采样数; 评审修复: 深度/模板/
        // 采样数此前不比对, 深度格式不匹配的管线照常绑定 → VUID/UB)。
        auto const& Sig = P->renderingSignature();
        if (Sig.ColorAttachmentCount != ActiveSignature.ColorAttachmentCount) {
            throw std::logic_error("bindPipeline: 管线颜色附件数与当前渲染通道不符");
        }
        for (uint32_t I = 0; I < ActiveSignature.ColorAttachmentCount; ++I) {
            if (Sig.ColorFormats[I] != ActiveSignature.ColorFormats[I]) {
                throw std::logic_error("bindPipeline: 管线颜色附件格式与当前渲染通道不符");
            }
        }
        if (Sig.DepthFormat != ActiveSignature.DepthFormat) {
            throw std::logic_error("bindPipeline: 管线深度格式与当前渲染通道不符");
        }
        if (Sig.StencilFormat != ActiveSignature.StencilFormat) {
            throw std::logic_error("bindPipeline: 管线模板格式与当前渲染通道不符");
        }
        if (Sig.Samples != ActiveSignature.Samples) {
            throw std::logic_error("bindPipeline: 管线采样数与当前渲染通道不符");
        }
    }
    Retained.retain(Pipeline);
    BoundPoint = P->getType() == EPipelineType::Compute ? vk::PipelineBindPoint::eCompute
                                                        : vk::PipelineBindPoint::eGraphics;
    Handle.bindPipeline(BoundPoint, P->vkPipeline());
    if (P->getType() == EPipelineType::Graphics) {
        BoundGraphicsPipeline = Pipeline;
    }
}

void VulkanCommandList::bindBindGroups(const std::shared_ptr<RPipelineLayout> &Layout, uint32_t FirstGroup,
                                       std::span<const std::shared_ptr<RBindGroup>> Groups,
                                       std::span<const uint32_t> DynamicOffsets) {
    requireRecording("bindBindGroups");
    auto *L = static_cast<VulkanPipelineLayout *>(Layout.get());
    std::vector<vk::DescriptorSet> Sets;
    Sets.reserve(Groups.size());
    for (const auto &Group : Groups) {
        Sets.push_back(static_cast<VulkanBindGroup *>(Group.get())->vkSet());
        Retained.retain(Group);
    }
    Retained.retain(Layout);
    Handle.bindDescriptorSets(BoundPoint, L->vkLayout(), FirstGroup, Sets, DynamicOffsets);
}

void VulkanCommandList::bindVertexBuffers(uint32_t FirstBinding, std::span<const VertexBufferBinding> Bindings) {
    requireRecording("bindVertexBuffers");
    std::vector<vk::Buffer> Buffers;
    std::vector<vk::DeviceSize> Offsets;
    Buffers.reserve(Bindings.size());
    Offsets.reserve(Bindings.size());
    for (const auto &B : Bindings) {
        Buffers.push_back(vkBuf(B.Buffer)->vkBuffer());
        Offsets.push_back(B.Offset);
        Retained.retain(B.Buffer);
    }
    Handle.bindVertexBuffers(FirstBinding, Buffers, Offsets);
}

void VulkanCommandList::bindIndexBuffer(const std::shared_ptr<RBuffer> &Buffer, DeviceSizeType Offset,
                                        EIndexFormat Format) {
    requireRecording("bindIndexBuffer");
    Retained.retain(Buffer);
    Handle.bindIndexBuffer(vkBuf(Buffer)->vkBuffer(), Offset, toVkIndexType(Format));
}

// ---------------------------------------------------------------------------
// 拷贝 / 清除
// ---------------------------------------------------------------------------

void VulkanCommandList::copyBuffer(const std::shared_ptr<RBuffer> &Src, const std::shared_ptr<RBuffer> &Dst,
                                   std::span<const BufferCopyRegion> Regions) {
    requireRecording("copyBuffer");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::BufferCopy> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back({ R.SourceOffset, R.DestinationOffset, R.Size == 0 ? VK_WHOLE_SIZE : R.Size });
    }
    Handle.copyBuffer(vkBuf(Src)->vkBuffer(), vkBuf(Dst)->vkBuffer(), Raw);
}

void VulkanCommandList::copyBufferToImage(const std::shared_ptr<RBuffer> &Src, const std::shared_ptr<RImage> &Dst,
                                          std::span<const BufferImageCopyRegion> Regions) {
    requireRecording("copyBufferToImage");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::BufferImageCopy> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back(toVkBufferImageCopy(R));
    }
    Handle.copyBufferToImage(vkBuf(Src)->vkBuffer(), vkImg(Dst)->vkImage(),
                             vk::ImageLayout::eTransferDstOptimal, Raw);
}

void VulkanCommandList::copyImageToBuffer(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RBuffer> &Dst,
                                          std::span<const BufferImageCopyRegion> Regions) {
    requireRecording("copyImageToBuffer");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::BufferImageCopy> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back(toVkBufferImageCopy(R));
    }
    Handle.copyImageToBuffer(vkImg(Src)->vkImage(), vk::ImageLayout::eTransferSrcOptimal,
                             vkBuf(Dst)->vkBuffer(), Raw);
}

void VulkanCommandList::copyImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                                  std::span<const ImageCopyRegion> Regions) {
    requireRecording("copyImage");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::ImageCopy> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back({ vk::ImageSubresourceLayers{ toVkImageAspect(R.Source.Aspect), R.Source.BaseMip,
                                                    R.Source.BaseLayer, R.Source.LayerCount },
                        vk::Offset3D{ R.SourceOffset.X, R.SourceOffset.Y, R.SourceOffset.Z },
                        vk::ImageSubresourceLayers{ toVkImageAspect(R.Destination.Aspect), R.Destination.BaseMip,
                                                    R.Destination.BaseLayer, R.Destination.LayerCount },
                        vk::Offset3D{ R.DestinationOffset.X, R.DestinationOffset.Y, R.DestinationOffset.Z },
                        vk::Extent3D{ R.Extent.Width, R.Extent.Height, R.Extent.Depth } });
    }
    Handle.copyImage(vkImg(Src)->vkImage(), vk::ImageLayout::eTransferSrcOptimal,
                     vkImg(Dst)->vkImage(), vk::ImageLayout::eTransferDstOptimal, Raw);
}

void VulkanCommandList::blitImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                                  std::span<const ImageBlitRegion> Regions, EFilterMode Filter) {
    requireRecording("blitImage");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::ImageBlit> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back({ vk::ImageSubresourceLayers{ toVkImageAspect(R.Source.Aspect), R.Source.BaseMip,
                                                    R.Source.BaseLayer, R.Source.LayerCount },
                        { vk::Offset3D{ R.SourceOffsets[0].X, R.SourceOffsets[0].Y, R.SourceOffsets[0].Z },
                          vk::Offset3D{ R.SourceOffsets[1].X, R.SourceOffsets[1].Y, R.SourceOffsets[1].Z } },
                        vk::ImageSubresourceLayers{ toVkImageAspect(R.Destination.Aspect), R.Destination.BaseMip,
                                                    R.Destination.BaseLayer, R.Destination.LayerCount },
                        { vk::Offset3D{ R.DestinationOffsets[0].X, R.DestinationOffsets[0].Y, R.DestinationOffsets[0].Z },
                          vk::Offset3D{ R.DestinationOffsets[1].X, R.DestinationOffsets[1].Y, R.DestinationOffsets[1].Z } } });
    }
    Handle.blitImage(vkImg(Src)->vkImage(), vk::ImageLayout::eTransferSrcOptimal,
                     vkImg(Dst)->vkImage(), vk::ImageLayout::eTransferDstOptimal, Raw, toVkFilter(Filter));
}

void VulkanCommandList::resolveImage(const std::shared_ptr<RImage> &Src, const std::shared_ptr<RImage> &Dst,
                                     std::span<const ImageResolveRegion> Regions) {
    requireRecording("resolveImage");
    Retained.retain(Src);
    Retained.retain(Dst);
    std::vector<vk::ImageResolve> Raw;
    Raw.reserve(Regions.size());
    for (const auto &R : Regions) {
        Raw.push_back({ vk::ImageSubresourceLayers{ toVkImageAspect(R.Source.Aspect), R.Source.BaseMip,
                                                    R.Source.BaseLayer, R.Source.LayerCount },
                        vk::Offset3D{ R.SourceOffset.X, R.SourceOffset.Y, R.SourceOffset.Z },
                        vk::ImageSubresourceLayers{ toVkImageAspect(R.Destination.Aspect), R.Destination.BaseMip,
                                                    R.Destination.BaseLayer, R.Destination.LayerCount },
                        vk::Offset3D{ R.DestinationOffset.X, R.DestinationOffset.Y, R.DestinationOffset.Z },
                        vk::Extent3D{ R.Extent.Width, R.Extent.Height, R.Extent.Depth } });
    }
    Handle.resolveImage(vkImg(Src)->vkImage(), vk::ImageLayout::eTransferSrcOptimal,
                        vkImg(Dst)->vkImage(), vk::ImageLayout::eTransferDstOptimal, Raw);
}

bool VulkanCommandList::fillBuffer(const std::shared_ptr<RBuffer> &Buffer, DeviceSizeType Offset,
                                   DeviceSizeType Size, uint32_t Value) {
    requireRecording("fillBuffer");
    Retained.retain(Buffer);
    Handle.fillBuffer(vkBuf(Buffer)->vkBuffer(), Offset, Size == 0 ? VK_WHOLE_SIZE : Size, Value);
    return true;
}

void VulkanCommandList::clearColorImage(const std::shared_ptr<RImage> &Image, const ClearColorValue &Color,
                                        std::span<const ImageSubresourceRange> Ranges) {
    requireRecording("clearColorImage");
    Retained.retain(Image);
    std::vector<vk::ImageSubresourceRange> Raw;
    Raw.reserve(Ranges.size());
    for (const auto &R : Ranges) {
        Raw.push_back(toVkSubresourceRange(R));
    }
    Handle.clearColorImage(vkImg(Image)->vkImage(), vk::ImageLayout::eGeneral,
                           vk::ClearColorValue{ std::array<float, 4>{ Color.R, Color.G, Color.B, Color.A } }, Raw);
}

void VulkanCommandList::clearDepthStencilImage(const std::shared_ptr<RImage> &Image, const ClearDepthStencilValue &Value,
                                               std::span<const ImageSubresourceRange> Ranges) {
    requireRecording("clearDepthStencilImage");
    Retained.retain(Image);
    std::vector<vk::ImageSubresourceRange> Raw;
    Raw.reserve(Ranges.size());
    for (const auto &R : Ranges) {
        Raw.push_back(toVkSubresourceRange(R));
    }
    Handle.clearDepthStencilImage(vkImg(Image)->vkImage(), vk::ImageLayout::eGeneral,
                                  vk::ClearDepthStencilValue{ Value.Depth, Value.Stencil }, Raw);
}

// ---------------------------------------------------------------------------
// 绘制 / 调度
// ---------------------------------------------------------------------------

void VulkanCommandList::draw(uint32_t VertexCount, uint32_t InstanceCount,
                             uint32_t FirstVertex, uint32_t FirstInstance) {
    requireRecording("draw");
    Handle.draw(VertexCount, InstanceCount, FirstVertex, FirstInstance);
}

void VulkanCommandList::drawIndexed(uint32_t IndexCount, uint32_t InstanceCount,
                                    uint32_t FirstIndex, int32_t VertexOffset, uint32_t FirstInstance) {
    requireRecording("drawIndexed");
    Handle.drawIndexed(IndexCount, InstanceCount, FirstIndex, VertexOffset, FirstInstance);
}

void VulkanCommandList::drawIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) {
    requireRecording("drawIndirect");
    Retained.retain(Args);
    Handle.drawIndirect(vkBuf(Args)->vkBuffer(), Offset, 1, 0);
}

void VulkanCommandList::drawIndexedIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) {
    requireRecording("drawIndexedIndirect");
    Retained.retain(Args);
    Handle.drawIndexedIndirect(vkBuf(Args)->vkBuffer(), Offset, 1, 0);
}

void VulkanCommandList::dispatch(uint32_t X, uint32_t Y, uint32_t Z) {
    requireRecording("dispatch");
    Handle.dispatch(X, Y, Z);
}

void VulkanCommandList::dispatchIndirect(const std::shared_ptr<RBuffer> &Args, DeviceSizeType Offset) {
    requireRecording("dispatchIndirect");
    Retained.retain(Args);
    Handle.dispatchIndirect(vkBuf(Args)->vkBuffer(), Offset);
}

void VulkanCommandList::drawMeshTasks(uint32_t GroupCountX, uint32_t GroupCountY, uint32_t GroupCountZ) {
    if (!Device->capabilities().MeshShader) {
        throw std::logic_error("drawMeshTasks: 设备不支持网格着色器");
    }
    requireRecording("drawMeshTasks");
    Handle.drawMeshTasksEXT(GroupCountX, GroupCountY, GroupCountZ);
}

// ---------------------------------------------------------------------------
// 查询
// ---------------------------------------------------------------------------

void VulkanCommandList::resetQueries(const std::shared_ptr<RQueryPool> &Pool, uint32_t First, uint32_t Count) {
    requireRecording("resetQueries");
    Retained.retain(Pool);
    Handle.resetQueryPool(vkPool(Pool)->vkPool(), First, Count);
}

void VulkanCommandList::beginQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) {
    requireRecording("beginQuery");
    Retained.retain(Pool);
    vk::QueryControlFlags Flags{};
    if (vkPool(Pool)->getDescriptor().Type == EQueryType::Occlusion && Device->features().OcclusionQueryPrecise) {
        Flags = vk::QueryControlFlagBits::ePrecise;
    }
    Handle.beginQuery(vkPool(Pool)->vkPool(), Query, Flags);
}

void VulkanCommandList::endQuery(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) {
    requireRecording("endQuery");
    Retained.retain(Pool);
    Handle.endQuery(vkPool(Pool)->vkPool(), Query);
}

void VulkanCommandList::writeTimestamp(const std::shared_ptr<RQueryPool> &Pool, uint32_t Query) {
    requireRecording("writeTimestamp");
    Retained.retain(Pool);
    Handle.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, vkPool(Pool)->vkPool(), Query);
}

bool VulkanCommandList::copyQueryResults(const std::shared_ptr<RQueryPool> &Pool, uint32_t First, uint32_t Count,
                                         const std::shared_ptr<RBuffer> &Dst, DeviceSizeType Offset,
                                         DeviceSizeType Stride) {
    requireRecording("copyQueryResults");
    Retained.retain(Pool);
    Retained.retain(Dst);
    Handle.copyQueryPoolResults(vkPool(Pool)->vkPool(), First, Count, vkBuf(Dst)->vkBuffer(),
                                Offset, Stride, vk::QueryResultFlagBits::e64);
    return true;
}

// ---------------------------------------------------------------------------
// 光线追踪(最小集: 空几何构建 + traceRays)
// ---------------------------------------------------------------------------

bool VulkanCommandList::buildAccelerationStructures(std::span<const AccelerationStructureDescriptor> Builds) {
    if (!Device->capabilities().AccelerationStructure) return false;
    requireRecording("buildAccelerationStructures");
    const auto Fn = Device->handle().getProcAddr("vkCmdBuildAccelerationStructuresKHR");
    if (!Fn) return false;
    auto BuildFn = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(Fn);
    // 最小集: 空几何构建(geometryCount = 0 合法), 用于 AS 初始化/清零;
    // 带几何的构建需引擎扩展几何描述接口。
    for (const auto &Build : Builds) {
        if (!Build.Structure) {
            continue;
        }
        Retained.retain(Build.Buffer);
        Retained.retain(Build.Structure);
        auto *AS = static_cast<VulkanAccelerationStructure *>(Build.Structure.get());
        VkAccelerationStructureBuildGeometryInfoKHR Info{};
        Info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        Info.type = Build.Type == EAccelerationStructureType::TopLevel
                        ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
                        : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        Info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        Info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        Info.geometryCount = 0;
        Info.dstAccelerationStructure = AS->vkAS();
        const VkAccelerationStructureBuildRangeInfoKHR *Range = nullptr;
        BuildFn(static_cast<VkCommandBuffer>(*Handle), 1, &Info, &Range);
    }
    return true;
}

bool VulkanCommandList::traceRays(const TraceRaysDescriptor &Desc) {
    if (!Device->capabilities().RayTracing) return false;
    requireRecording("traceRays");
    const auto Fn = Device->handle().getProcAddr("vkCmdTraceRaysKHR");
    if (!Fn) return false;
    auto TraceFn = reinterpret_cast<PFN_vkCmdTraceRaysKHR>(Fn);
    // 每个 SBT region 单条记录: 句柄尺寸取设备实际值(评审修复: 硬编码 32
    // 在 AMD 上错位 —— shaderGroupHandleSize 为 16B)。零值防御(属性未查询/
    // 设备异常)时回退 32 并保持功能可运行。
    const uint64_t HandleSize = Device->rayTracingPipelineProperties().shaderGroupHandleSize != 0
                                    ? Device->rayTracingPipelineProperties().shaderGroupHandleSize
                                    : 32;
    const uint64_t Stride = HandleSize;
    Retained.retain(Desc.RaygenShaderBindingTable);
    Retained.retain(Desc.MissShaderBindingTable);
    Retained.retain(Desc.HitShaderBindingTable);
    Retained.retain(Desc.CallableShaderBindingTable);
    VkStridedDeviceAddressRegionKHR Regions[4]{};
    if (Desc.RaygenShaderBindingTable) {
        Regions[0] = { vkBuf(Desc.RaygenShaderBindingTable)->getDeviceAddress(), Stride, Stride };
    }
    if (Desc.MissShaderBindingTable) {
        Regions[1] = { vkBuf(Desc.MissShaderBindingTable)->getDeviceAddress(), Stride, Stride };
    }
    if (Desc.HitShaderBindingTable) {
        Regions[2] = { vkBuf(Desc.HitShaderBindingTable)->getDeviceAddress(), Stride, Stride };
    }
    if (Desc.CallableShaderBindingTable) {
        Regions[3] = { vkBuf(Desc.CallableShaderBindingTable)->getDeviceAddress(), Stride, Stride };
    }
    TraceFn(static_cast<VkCommandBuffer>(*Handle), 0, 0, 0, 0, Desc.Width, Desc.Height, Desc.Depth);
    return true;
}

// ---------------------------------------------------------------------------
// 调试标签 / 二级列表
// ---------------------------------------------------------------------------

void VulkanCommandList::beginDebugLabel(std::string_view Name, const std::array<float, 4> &Color) {
    if (!Device->debugUtilsSupported()) return;
    const auto Fn = Device->handle().getProcAddr("vkCmdBeginDebugUtilsLabelEXT");
    if (!Fn) return;
    auto LabelFn = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(Fn);
    VkDebugUtilsLabelEXT Label{};
    Label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    Label.pLabelName = Name.data();
    for (int I = 0; I < 4; ++I) Label.color[I] = Color[I];
    LabelFn(static_cast<VkCommandBuffer>(*Handle), &Label);
}

void VulkanCommandList::insertDebugLabel(std::string_view Name, const std::array<float, 4> &Color) {
    if (!Device->debugUtilsSupported()) return;
    const auto Fn = Device->handle().getProcAddr("vkCmdInsertDebugUtilsLabelEXT");
    if (!Fn) return;
    auto LabelFn = reinterpret_cast<PFN_vkCmdInsertDebugUtilsLabelEXT>(Fn);
    VkDebugUtilsLabelEXT Label{};
    Label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    Label.pLabelName = Name.data();
    for (int I = 0; I < 4; ++I) Label.color[I] = Color[I];
    LabelFn(static_cast<VkCommandBuffer>(*Handle), &Label);
}

void VulkanCommandList::endDebugLabel() {
    if (!Device->debugUtilsSupported()) return;
    const auto Fn = Device->handle().getProcAddr("vkCmdEndDebugUtilsLabelEXT");
    if (!Fn) return;
    auto LabelFn = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(Fn);
    LabelFn(static_cast<VkCommandBuffer>(*Handle));
}

void VulkanCommandList::executeSecondary(std::span<const std::shared_ptr<RCommandList>> Lists) {
    requireRecording("executeSecondary");
    requireInsideRendering("executeSecondary");
    // 评审修复契约: 动态渲染下执行二级列表要求本渲染实例声明过
    // AllowSecondaryContents(否则 vkCmdBeginRendering 未置 SECONDARY 位,
    // executeCommands 违反 VUID-vkCmdExecuteCommands-commandBuffer-06024);
    // 明确报错优于校验层静默 UB。
    if (Device->capabilities().DynamicRendering && !RenderingAllowsSecondary) {
        throw std::logic_error(
            "executeSecondary: 当前渲染实例未声明 AllowSecondaryContents"
            "(动态渲染下执行二级列表必须显式声明; 且该 pass 内不得混发内联绘制)");
    }
    std::vector<vk::CommandBuffer> Buffers;
    Buffers.reserve(Lists.size());
    for (const auto &List : Lists) {
        auto *VL = static_cast<VulkanCommandList *>(List.get());
        if (VL->getLevel() != ECommandListLevel::Secondary || VL->getState() != ECommandListState::Executable) {
            throw std::logic_error("executeSecondary: 二级列表未处于 Executable 状态");
        }
        Buffers.push_back(VL->vkCommandBuffer());
        ExecutedSecondaries.push_back(std::static_pointer_cast<VulkanCommandList>(List));
    }
    Handle.executeCommands(Buffers);
}

} // namespace pictor::rhi
