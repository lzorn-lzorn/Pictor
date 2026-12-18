//
// Game.cpp — 游戏模块实现: 三角形渲染资源与逐帧录制.
//
// 线程模型:
//   * tick() 在主线程序列执行: beginFrame(等待槽位 fence → RhiThread acquire)
//     → 录制本帧命令列表 → submitFrame(move 到 RhiThread 提交 + 呈现);
//   * RhiThread 由 RhiSystem 持有, 在引擎初始化时启动, 提交与呈现独占执行.
//

#include <game/Game.hpp>

#include <infra/logger/Logger.hpp>
#include <infra/rhi/Rhi.hpp>
#include <infra/rhi/RhiSystem.hpp>

#include <triangle_vert_spv.h>
#include <triangle_frag_spv.h>

#include <array>
#include <cstring>
#include <exception>
#include <vector>

DECLARE_LOG_CATEGORY(LogGame, "#FFB74D");

namespace pictor {
namespace {

// 顶点: location 0 = float2 位置, location 1 = float3 颜色(与 shader 一致)
struct Vertex final {
    float X, Y;
    float R, G, B;
};

constexpr std::array<Vertex, 3> TriangleVertices = { {
    {  0.0f, -0.5f, 1.0f, 0.0f, 0.0f },
    {  0.5f,  0.5f, 0.0f, 1.0f, 0.0f },
    { -0.5f,  0.5f, 0.0f, 0.0f, 1.0f },
} };

template <size_t N>
std::vector<std::byte> makeSpirv(unsigned char const (&Bytes)[N]) {
    std::vector<std::byte> Out(N);
    std::memcpy(Out.data(), Bytes, N);
    return Out;
}

} // namespace

// ============================ 生命周期 ======================================

bool Game::initialize() {
    auto& System = rhi::RhiSystem::self();
    if (!System.isInitialized()) {
        return false;
    }

    try {
        auto& Device = System.device();

        rhi::ShaderDescriptor VsDesc;
        VsDesc.Stage = rhi::EShaderStage_t::Vertex;
        VsDesc.Binary = rhi::ShaderBinary{ rhi::EShaderBinaryFormat::SPIRV, makeSpirv(triangle_vert_spv) };
        VsDesc.EntryPoint = "main";
        VertexShader = Device.createShader(VsDesc);

        rhi::ShaderDescriptor PsDesc;
        PsDesc.Stage = rhi::EShaderStage_t::Pixel;
        PsDesc.Binary = rhi::ShaderBinary{ rhi::EShaderBinaryFormat::SPIRV, makeSpirv(triangle_frag_spv) };
        PsDesc.EntryPoint = "main";
        PixelShader = Device.createShader(PsDesc);

        rhi::BufferDescriptor VbDesc;
        VbDesc.Size = sizeof(TriangleVertices);
        VbDesc.Usage = rhi::EBufferUsage_t::Vertex;
        VbDesc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        VertexBuffer = Device.createBuffer(VbDesc);
        std::memcpy(VertexBuffer->map(), TriangleVertices.data(), sizeof(TriangleVertices));
        VertexBuffer->unmap();

        rhi::RenderingSignature Signature;
        Signature.ColorFormats[0] = System.swapchain()->getFormat();
        Signature.ColorAttachmentCount = 1;

        rhi::VertexInputState VertexInput;
        VertexInput.Buffers.push_back({ 0, sizeof(Vertex), rhi::EVertexInputRate::PerVertex });
        VertexInput.Attributes.push_back({ 0, 0, 0, rhi::EVertexFormat::Float2 });
        VertexInput.Attributes.push_back({ 1, 0, sizeof(float) * 2, rhi::EVertexFormat::Float3 });

        rhi::GraphicsPipelineDescriptor PipeDesc;
        PipeDesc.Layout = Device.createPipelineLayout({});
        PipeDesc.Rendering = Signature;
        PipeDesc.Vertex.Shader = VertexShader;
        PipeDesc.Pixel.Shader = PixelShader;
        PipeDesc.VertexInput = VertexInput;
        PipeDesc.Rasterizer.Cull = rhi::ECullMode::None;
        Pipeline = Device.createGraphicsPipeline(PipeDesc);
    } catch (std::exception const& Error) {
        LOG_ERROR(LogGame, "渲染资源创建失败: {}", Error.what());
        shutdown();
        return false;
    }

    LOG_INFO(LogGame, "游戏资源就绪(着色器 / 顶点缓冲 / 管线)");
    return true;
}

void Game::shutdown() noexcept {
    // 排空在途帧后释放资源: waitForAllFrames 只等待槽位 fence, 不触碰队列
    // 对象, 在 RhiThread 仍存活时安全(RhiSystem::shutdown 的 vkDeviceWaitIdle
    // 必须等提交线程停止后才能调用, 而本函数运行于其之前).
    if (rhi::RhiSystem::self().isInitialized()) {
        rhi::RhiSystem::self().waitForAllFrames();
    }
    Pipeline.reset();
    VertexBuffer.reset();
    PixelShader.reset();
    VertexShader.reset();
}

// ============================ 帧循环 ========================================

void Game::tick(float DeltaSeconds) {
    (void)DeltaSeconds;   // 示例无游戏逻辑; 保留参数供后续使用

    auto& System = rhi::RhiSystem::self();
    if (!System.isInitialized()) {
        return;
    }

    // ① 主线程: 等待槽位 fence → RhiThread acquire
    auto Slot = System.beginFrame();
    if (!Slot) {
        return;   // 无可用槽位 / 交换链过期(等待重建)
    }

    auto Cmd = System.commandList(Slot->Index);
    auto Swapchain = System.swapchain();
    if (!Cmd || !Swapchain) {
        return;
    }
    uint32_t const Width = System.swapchainWidth();
    uint32_t const Height = System.swapchainHeight();

    // ② 录制本帧: 交换链屏障 → 三角形 → 呈现屏障
    try {
        Cmd->begin();
        {
            rhi::ImageBarrier ToColor;
            ToColor.Image = Swapchain->getImage(Slot->ImageIndex);
            ToColor.Before = rhi::EResourceState::Undefined;
            ToColor.After = rhi::EResourceState::ColorAttachment;
            Cmd->imageBarriers(std::array<rhi::ImageBarrier, 1>{ ToColor });
        }
        {
            rhi::ColorAttachmentInfo Color;
            Color.View = Swapchain->getImageView(Slot->ImageIndex);
            Color.LoadOp = rhi::ELoadOp::Clear;
            Color.StoreOp = rhi::EStoreOp::Store;
            Color.ClearValue = rhi::ClearColorValue{ 0.02f, 0.02f, 0.03f, 1.0f };

            std::array<rhi::ColorAttachmentInfo, 1> const Colors{ Color };
            rhi::RenderingInfo Rendering;
            Rendering.Area = rhi::RenderArea{ 0, 0, Width, Height };
            Rendering.Colors = Colors;
            Cmd->beginRendering(Rendering);

            Cmd->setViewports(std::array<rhi::Viewport, 1>{
                rhi::Viewport{ 0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height), 0.0f, 1.0f } });
            Cmd->setScissors(std::array<rhi::RenderArea, 1>{ rhi::RenderArea{ 0, 0, Width, Height } });
            Cmd->bindPipeline(Pipeline);
            rhi::VertexBufferBinding const Binding{ VertexBuffer, 0 };
            Cmd->bindVertexBuffers(0, std::array<rhi::VertexBufferBinding, 1>{ Binding });
            Cmd->draw(3);
            Cmd->endRendering();
        }
        {
            rhi::ImageBarrier ToPresent;
            ToPresent.Image = Swapchain->getImage(Slot->ImageIndex);
            ToPresent.Before = rhi::EResourceState::ColorAttachment;
            ToPresent.After = rhi::EResourceState::Present;
            Cmd->imageBarriers(std::array<rhi::ImageBarrier, 1>{ ToPresent });
        }
        Cmd->end();
    } catch (std::exception const& Error) {
        // 录制失败: 复位列表后仍照常提交(空列表), 保持"槽位消费必提交"的
        // 不变量 —— 否则该槽位的提交确认栅栏永远不置位, 下一帧在
        // waitSlotCommitted 上死锁.
        Cmd->reset();
        LOG_ERROR(LogGame, "帧录制失败: {}", Error.what());
    }

    // ③ 提交到 RhiThread(提交 + 呈现; 列表经 move 交接)
    System.submitFrame(*Slot);
}

} // namespace pictor
