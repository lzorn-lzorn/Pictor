// OfflineSession.cpp — 离线渲染会话(headless 设备 + 确定性帧 + 读回)。
// ============================================================================
//
// 与实时共用 SceneRenderGraph / 材质 / 网格 / UI 渲染管线: backbuffer 由
// 离屏纹理导入 RDG, 帧不经过交换链 acquire/present, 帧号即确定性来源。
//
// 同步模型(单命令列表 + 单 fence, MaxFramesInFlight=1):
//   submit 后 fence 未决; 下一次 renderFrame 或 readback 先等待再复位;
//   瞬态堆子分配在 fence 通过后交还(RdgExecutor::releaseTransient)。
//   读回后离屏图像保持 CopySrc 布局 —— 下帧 RDG 首个屏障
//   Undefined→ColorAttachment 会丢弃旧内容并完成布局转换, 无需手工回转。

#include <mirfak/offline/OfflineSession.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/TextureRegistry.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/rdg/RDG.hpp>
#include <mirfak/render/SceneRenderGraph.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/ui/UI.hpp>
#include <mirfak/ui/UIRenderer.hpp>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace pictor::mirfak::offline {

namespace {

    /** @brief 渲染目标格式 → 每像素字节数(仅支持可读回格式)。 */
    [[nodiscard]] constexpr std::optional<uint32_t> bytesPerPixel(rhi::EFormat Format) noexcept
    {
        switch (Format) {
            case rhi::EFormat::RGBA8_UNorm:   return 4;
            // 修复 H6: sRGB 渲染目标(硬件编码)读回同为 4B/像素, 字节已是
            // sRGB 编码 —— sink 直通即可与实时窗口外观一致。Vulkan 后端映射
            // eR8G8B8A8Srgb(VulkanConversions.hpp)支持颜色附件渲染。
            case rhi::EFormat::RGBA8_sRGB:    return 4;
            case rhi::EFormat::RGBA32_Float:  return 16;
            // 注: BGRA8_sRGB 有意不支持 —— 通道序与 sink 的 RGBA 假设不符。
            default:                          return std::nullopt;
        }
    }

    /** @brief 渲染目标格式 → 图像输出格式。 */
    [[nodiscard]] constexpr std::optional<EPixelFormat> toSinkFormat(rhi::EFormat Format) noexcept
    {
        switch (Format) {
            case rhi::EFormat::RGBA8_UNorm:   return EPixelFormat::RGBA8_UNorm;
            // sRGB 目标: 字节已由硬件编码, sink 按 RGBA8_UNorm 直通(见 ImageSink.hpp)。
            case rhi::EFormat::RGBA8_sRGB:    return EPixelFormat::RGBA8_UNorm;
            case rhi::EFormat::RGBA32_Float:  return EPixelFormat::RGBA32_Float;
            default:                          return std::nullopt;
        }
    }

} // namespace

struct OfflineSession::Impl
{
    // ---- 设备栈 ----
    std::unique_ptr<rhi::IRHI> Rhi;
    std::shared_ptr<rhi::RDevice> Device;
    std::shared_ptr<rhi::RQueue> Queue;
    std::unique_ptr<RenderBackend> Backend;                 // 设备侧缓存集(网格/材质/UI)
    std::unique_ptr<render::SceneRenderGraph> Graph;        // 帧编排(与实时共用)
    std::unique_ptr<rdg::RdgExecutor> Executor;             // RDG 执行器(瞬态堆)
    rdg::RdgCache PlanCache;                                // 计划缓存(跨帧复用)
    rdg::ExecContext ExecCtx;                               // 执行期资源(保留至 fence 通过)

    // ---- 离屏渲染目标 / 读回 ----
    std::shared_ptr<rhi::RImage> Image;                     // Target | TransferSrc, GPUOnly
    std::shared_ptr<rhi::RImageView> View;
    std::shared_ptr<rhi::RBuffer> Readback;                 // GPUToCPU, W*H*bpp
    std::shared_ptr<rhi::RCommandList> CommandList;
    std::shared_ptr<rhi::RFence> Fence;

    // ---- 帧数据 ----
    scene::RenderScene Scene;
    OfflineSettings Settings;
    uint32_t BytesPerPixel{0};
    bool Pending{false};     // 已提交且 fence 未决
    bool Initialized{false};

    /** @brief 等待在途帧完成(幂等; 未提交时 no-op)。 */
    void waitForPending() noexcept
    {
        if (!Pending || !Fence) {
            return;
        }
        (void)Fence->wait(); // 无限超时; 失败视为已完成
        Fence->reset();
        Pending = false;
        if (Executor) {
            Executor->releaseTransient(); // 瞬态子分配交还(下帧复用)
        }
        ExecCtx = rdg::ExecContext{};     // 执行期资源引用已可释放
    }
};

OfflineSession::OfflineSession()
    // 注: 成员名 Impl 与嵌套类型 Impl 同名, 模板实参需用 elaborated-type-specifier
    : Impl(std::make_unique<struct OfflineSession::Impl>())
{
}

OfflineSession::~OfflineSession()
{
    shutdown();
}

bool OfflineSession::initialize(OfflineSettings const& Settings)
{
    if (Impl->Initialized) {
        shutdown(); // 重新初始化前释放旧设备栈
    }
    Impl->Settings = Settings;

    std::optional<uint32_t> const Bpp = bytesPerPixel(Settings.Format);
    if (!Bpp) {
        std::fprintf(stderr, "OfflineSession::initialize: 不支持的渲染目标格式(%u)\n",
                     static_cast<uint32_t>(Settings.Format));
        return false;
    }

    try {
        // 1) headless 设备栈(无窗口句柄, infra 已支持)
        Impl->Rhi = rhi::CreateVulkanRHI();
        if (!Impl->Rhi) {
            throw std::runtime_error("CreateVulkanRHI 失败");
        }
        Impl->Rhi->initialize(nullptr); // headless: 跳过表面创建
        Impl->Device = Impl->Rhi->createDevice(0, {});
        if (!Impl->Device) {
            throw std::runtime_error("createDevice 失败");
        }
        Impl->Queue = Impl->Device->getQueue(rhi::ECommandQueueType::Graphics);
        if (!Impl->Queue) {
            throw std::runtime_error("getQueue(Graphics) 失败");
        }

        // 2) 设备侧缓存集(网格/材质/着色器/UI)
        Impl->Backend = std::make_unique<RenderBackend>(*Impl->Device, Settings.MaxFramesInFlight);

        // 3) 离屏渲染目标(Target | TransferSrc, GPUOnly)
        rhi::ImageDescriptor ImageDesc;
        ImageDesc.Format      = Settings.Format;
        ImageDesc.Dimension   = rhi::EImageDimension::Texture2D;
        ImageDesc.Width       = Settings.Width;
        ImageDesc.Height      = Settings.Height;
        ImageDesc.Depth       = 1;
        ImageDesc.MipLevels   = 1;
        ImageDesc.ArrayLayers = 1;
        ImageDesc.Samples     = rhi::ESampleCount::Count1;
        ImageDesc.Usage       = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target) | rhi::EImageUsage_t::TransferSrc;
        ImageDesc.SharingMode = rhi::ESharingMode::Exclusive;
        ImageDesc.Tiling      = rhi::EImageTiling::Optimal;
        ImageDesc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        ImageDesc.DebugName   = "OfflineBackbuffer";
        Impl->Image = Impl->Device->createImage(ImageDesc);
        Impl->View = Impl->Device->createImageView(rhi::ImageViewDescriptor{
            Impl->Image, Settings.Format, rhi::EImageDimension::Texture2D,
            rhi::EImageAspect::Color, 0, 1, 0, 1});
        if (!Impl->Image || !Impl->View) {
            throw std::runtime_error("离屏渲染目标创建失败");
        }

        // 4) 读回缓冲(GPUToCPU, W*H*bpp)
        rhi::BufferDescriptor ReadbackDesc;
        ReadbackDesc.Size        = uint64_t(Settings.Width) * Settings.Height * *Bpp;
        ReadbackDesc.Usage       = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferDst);
        ReadbackDesc.MemoryUsage = rhi::EMemoryUsage::GPUToCPU;
        ReadbackDesc.DebugName   = "OfflineReadback";
        Impl->Readback = Impl->Device->createBuffer(ReadbackDesc);
        if (!Impl->Readback) {
            throw std::runtime_error("读回缓冲创建失败");
        }

        // 5) 命令列表 + fence(未决)
        Impl->CommandList   = Impl->Device->createCommandList();
        Impl->Fence = Impl->Device->createFence(false);
        if (!Impl->CommandList || !Impl->Fence) {
            throw std::runtime_error("命令列表/fence 创建失败");
        }

        // 6) 帧编排(与实时共用 SceneRenderGraph)
        Impl->Executor = std::make_unique<rdg::RdgExecutor>(*Impl->Device,
                                                            Settings.MaxFramesInFlight);
        Impl->Graph    = std::make_unique<render::SceneRenderGraph>(*Impl->Backend);
        Impl->Graph->setSettings(Settings.Render);

        Impl->BytesPerPixel = *Bpp;
        Impl->Initialized   = true;
        return true;
    } catch (std::exception const& Error) {
        std::fprintf(stderr, "OfflineSession::initialize 失败: %s\n", Error.what());
        shutdown();
        return false;
    }
}

bool OfflineSession::renderFrame(scene::SceneSubmission const& Submission,
                                 ui::UIDrawList const* UIDrawList,
                                 uint64_t FrameIndex)
{
    if (!Impl->Initialized) {
        return false;
    }
    try {
        // 单命令列表/单 fence: 上一帧在途则等待(确定性时序)
        Impl->waitForPending();

        // 应用帧交换包(复制提交包后移动消费)
        scene::SceneSubmission Copy = Submission;
        Impl->Scene.apply(std::move(Copy));

        // W5: 离线路径未启用待定通道时为 0 成本 no-op; 启用后帧首落地。
        Impl->Backend->materials().applyPending();

        Impl->CommandList->reset();
        Impl->CommandList->begin();

        // 评审修复: 上传槽位 0 帧首复位(与实时路径 RenderService::recordFrame
        // 的 uploads().beginFrame 对称) —— 此前离线路径游标从不回收, staging
        // 区随帧单调增长(当前无 stage 调用属潜伏缺陷)。
        Impl->Backend->uploads().beginFrame(0);

        // UI 槽位 0 + 纹理命令/白图上传消费(渲染通道外; 与实时路径同源);
        // RDG 瞬态堆槽位 0 + 跨帧别名屏障(上一帧 fence 已 waitForPending)。
        Impl->Backend->ui().setFrameSlot(0);
        Impl->Backend->ui().drainTextureCommands(*Impl->CommandList);
        Impl->Backend->textures().drain(*Impl->CommandList, 0);
        Impl->Executor->beginFrame(0, *Impl->CommandList);

        render::FrameView View;
        View.Width          = Impl->Settings.Width;
        View.Height         = Impl->Settings.Height;
        View.LogicalWidth   = View.Width;
        View.LogicalHeight  = View.Height;
        View.BackbufferFormat = Impl->Settings.Format;
        View.BackbufferImage  = Impl->Image;
        View.BackbufferView   = Impl->View;
        View.ClearBackbuffer  = true;
        // ClearColor 用默认 {0.02,0.02,0.03,1}
        View.FrameSlot = 0;
        // 帧号截断契约: FrameView.FrameIndex 为 uint32(帧图哈希/资源 ring 均按
        // uint32), 单会话 2^32 帧内(@60fps ≈ 828 天)截断无损 —— 断言守护。
        assert(FrameIndex <= std::numeric_limits<uint32_t>::max());
        View.FrameIndex = static_cast<uint32_t>(FrameIndex);
        // W4 多视图参数化: 离线路径以场景相机填充 FrameView。
        View.Camera = Impl->Scene.camera();

        // 构图 + 编译 + 执行(计划按构图哈希缓存)。
        // UI: 单列表包一层 UISubmission 走多列表统一路径(与实时一致)。
        ui::UISubmission UISubmission;
        if (UIDrawList != nullptr) {
            UISubmission.DrawLists.push_back(*UIDrawList);
        }
        rdg::RDG G("offline");
        G.setDefaultSize(View.Width, View.Height);
        Impl->Graph->build(G, View, Impl->Scene, nullptr,
                           UIDrawList != nullptr ? &UISubmission : nullptr);
        rdg::RdgPlan const Plan = G.compile(Impl->PlanCache);
        Impl->Executor->execute(Plan, *Impl->CommandList, Impl->ExecCtx);

        // 渲染完成: 颜色附件 → 拷贝源 → 拷入读回缓冲
        rhi::ImageBarrier const ToCopySrc{
            Impl->Image,
            rhi::EResourceState::ColorAttachment,
            rhi::EResourceState::CopySrc,
            {rhi::EImageAspect::Color, 0, 1, 0, 1},
            std::nullopt,
            std::nullopt,
        };
        Impl->CommandList->imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopySrc, 1));
        rhi::BufferImageCopyRegion Region;
        Region.BufferOffset      = 0;
        Region.BufferRowLength   = 0; // 紧密排列
        Region.BufferImageHeight = 0;
        Region.Image             = {rhi::EImageAspect::Color, 0, 1, 0, 1};
        Region.ImageOffset       = {0, 0, 0};
        Region.ImageExtent       = {View.Width, View.Height, 1};
        Impl->CommandList->copyImageToBuffer(Impl->Image, Impl->Readback,
                                     std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
        // 图像保持在 CopySrc 布局(推荐做法): 下帧 RDG 首屏障
        // Undefined→ColorAttachment 丢弃内容并转回布局, 无需这里手工回转。

        Impl->CommandList->end();

        std::shared_ptr<rhi::RCommandList> const Lists[1]{Impl->CommandList};
        rhi::QueueSubmitDescriptor Submit;
        Submit.CommandLists = Lists;
        Submit.Fence        = Impl->Fence;
        Impl->Queue->submit(Submit);
        Impl->Pending = true;
        return true;
    } catch (std::exception const& Error) {
        std::fprintf(stderr, "OfflineSession::renderFrame 失败: %s\n", Error.what());
        try {
            Impl->CommandList->reset();
            Impl->Backend->ui().onFrameRecordingReset();   // 上传已作废, 下帧重传
        } catch (...) {
        }
        return false;
    } catch (...) {
        std::fprintf(stderr, "OfflineSession::renderFrame 失败: 未知异常\n");
        try {
            Impl->CommandList->reset();
            Impl->Backend->ui().onFrameRecordingReset();
        } catch (...) {
        }
        return false;
    }
}

std::vector<std::byte> OfflineSession::readback()
{
    if (!Impl->Initialized || !Impl->Pending || !Impl->Readback) {
        return {}; // 无在途帧
    }
    if (!Impl->Fence->wait()) {
        // 评审修复: fence 等待失败与 map 失败路径统一 —— 同样重置 Pending
        // 并报告, 否则在途帧标记残留, 后续 renderFrame 的 waitForPending 会
        // 反复等待同一失败 fence。
        std::fprintf(stderr, "OfflineSession::readback: fence 等待失败\n");
        Impl->Fence->reset();
        Impl->Pending = false;
        return {};
    }
    void* Mapped = Impl->Readback->map();
    if (Mapped == nullptr) {
        std::fprintf(stderr, "OfflineSession::readback: 读回缓冲 map 失败\n");
        Impl->Fence->reset();
        Impl->Pending = false;
        return {};
    }
    // 评审修复: 非 HostCoherent 平台(GPUToCPU 回退路径)必须先 invalidate,
    // 否则读到陈旧映射内容(与 RenderService 时间戳读回同模式)。
    Impl->Readback->invalidate(0, Impl->Readback->getDescriptor().Size);
    size_t const Size = size_t(Impl->Settings.Width) * Impl->Settings.Height * Impl->BytesPerPixel;
    std::vector<std::byte> Bytes(Size);
    std::memcpy(Bytes.data(), Mapped, Size);
    Impl->Readback->unmap();
    Impl->Fence->reset();
    Impl->Pending = false;
    return Bytes;
}

void OfflineSession::setSettings(RenderSettings Settings)
{
    Settings.bump();   // 版本推进 → 帧图计划缓存失效重编
    Impl->Settings.Render = Settings;
    if (Impl->Graph) {
        Impl->Graph->setSettings(Settings);
    }
}

bool OfflineSession::save(std::string_view Path, IImageSink& Sink)
{
    std::optional<EPixelFormat> const SinkFormat = toSinkFormat(Impl->Settings.Format);
    if (!SinkFormat) {
        std::fprintf(stderr, "OfflineSession::save: 不支持的渲染目标格式\n");
        return false;
    }
    std::vector<std::byte> const Pixels = readback();
    if (Pixels.empty()) {
        std::fprintf(stderr, "OfflineSession::save: 读回失败(无在途帧或缓冲不可映射)\n");
        return false;
    }
    // 修复 H7: 写出失败可检测 —— 返回值直通 Sink.write 的结果。
    return Sink.write(Path, Impl->Settings.Width, Impl->Settings.Height, *SinkFormat, Pixels);
}

void OfflineSession::shutdown() noexcept
{
    try {
        if (Impl->Queue) {
            Impl->Queue->waitIdle();
        }
    } catch (...) {
        // 设备可能已丢失; 释放路径继续
    }
    Impl->Graph.reset();
    Impl->Backend.reset();
    Impl->Executor.reset();
    Impl->ExecCtx = rdg::ExecContext{};
    Impl->PlanCache.clear();
    Impl->View.reset();
    Impl->Image.reset();
    Impl->Readback.reset();
    Impl->CommandList.reset();
    Impl->Fence.reset();
    Impl->Queue.reset();
    Impl->Device.reset();
    Impl->Rhi.reset();
    Impl->Pending      = false;
    Impl->Initialized  = false;
    Impl->BytesPerPixel = 0;
}

bool OfflineSession::isInitialized() const noexcept
{
    return Impl->Initialized;
}

uint32_t OfflineSession::width() const noexcept
{
    return Impl->Settings.Width;
}

uint32_t OfflineSession::height() const noexcept
{
    return Impl->Settings.Height;
}

rhi::EFormat OfflineSession::format() const noexcept
{
    return Impl->Settings.Format;
}

RenderBackend& OfflineSession::backend() noexcept
{
    return *Impl->Backend; // 契约: initialize 之后访问
}

} // namespace pictor::mirfak::offline
