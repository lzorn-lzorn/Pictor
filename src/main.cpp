// Pictor — 入口: GenericWindow + Vulkan RHI, 多线程提交架构.
//
// 线程模型(升级计划落地):
//   * 主线程:    窗口事件 / 帧编排(beginFrame → 派发录制 → submitFrame)
//   * 录制线程 ×2: 各自独占一个帧槽位, 录制完整帧命令列表
//   * RhiThread:  专用提交线程 —— 已录制的列表经 std::move 交接(零引用计数
//                 原子), 提交 + 呈现, 完成后列表归还槽位
//   * 后端:      接口 shared_ptr 所有权, 命令录制热路径在边界处截断为裸指针,
//                在途保活由 RetainedResources / 队列 Pending 跟踪 / deferRelease 兜底

#include <engine/platform/GenericPlatform.hpp>
#include <engine/rhi/Rhi.hpp>
#include <engine/rhi/RhiSystem.hpp>

#include <triangle_vert_spv.h>
#include <triangle_frag_spv.h>

#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

using namespace pictor;

namespace {

constexpr uint32_t WindowWidth = 1280;
constexpr uint32_t WindowHeight = 720;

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
std::vector<std::byte> makeSpirv(const unsigned char (&Bytes)[N]) {
    std::vector<std::byte> Out(N);
    std::memcpy(Out.data(), Bytes, N);
    return Out;
}

// ---------------------------------------------------------------------------
// 录制线程: 独占帧槽位, 录制完整一帧(交换链屏障 + 三角形 + 呈现屏障)
// ---------------------------------------------------------------------------
class Recorder final {
public:
    void start(uint32_t InSlot, std::shared_ptr<rhi::RPipeline> InPipeline,
               std::shared_ptr<rhi::RBuffer> InVertexBuffer) {
        Slot = InSlot;
        Pipeline = std::move(InPipeline);
        VertexBuffer = std::move(InVertexBuffer);
        Worker = std::jthread(&Recorder::run, this);
    }

    void stop() {
        {
            std::lock_guard Lock(Mutex);
            Stopping = true;
        }
        Condition.notify_all();
        if (Worker.joinable()) {
            Worker.join();
        }
    }

    // 主线程派发录制任务(槽位列表当前独占可用)
    void assign(uint32_t ImageIndex, uint32_t Width, uint32_t Height) {
        {
            std::lock_guard Lock(Mutex);
            Pending = RecordTask{ ImageIndex, Width, Height };
            Done = false;
        }
        Condition.notify_one();
    }

    // 主线程等待本次录制完成
    void waitDone() {
        std::unique_lock Lock(Mutex);
        Condition.wait(Lock, [&] { return Done || Stopping; });
    }

    [[nodiscard]] uint64_t framesRecorded() const noexcept { return FramesRecorded; }

private:
    struct RecordTask {
        uint32_t ImageIndex{0};
        uint32_t Width{1};
        uint32_t Height{1};
    };

    void run() {
        for (;;) {
            RecordTask Task;
            {
                std::unique_lock Lock(Mutex);
                Condition.wait(Lock, [&] { return Pending.has_value() || Stopping; });
                if (Stopping) {
                    return;
                }
                Task = *Pending;
                Pending.reset();
            }
            record(Task);
            {
                std::lock_guard Lock(Mutex);
                Done = true;
            }
            Condition.notify_one();
        }
    }

    void record(const RecordTask &Task) noexcept {
        try {
            auto &System = rhi::RhiSystem::self();
            auto Cmd = System.commandList(Slot);
            auto Swapchain = System.swapchain();

            Cmd->begin();
            {
                rhi::ImageBarrier ToColor;
                ToColor.Image = Swapchain->getImage(Task.ImageIndex);
                ToColor.Before = rhi::EResourceState::Undefined;
                ToColor.After = rhi::EResourceState::ColorAttachment;
                Cmd->imageBarriers(std::array<rhi::ImageBarrier, 1>{ ToColor });
            }
            {
                rhi::ColorAttachmentInfo Color;
                Color.View = Swapchain->getImageView(Task.ImageIndex);
                Color.LoadOp = rhi::ELoadOp::Clear;
                Color.StoreOp = rhi::EStoreOp::Store;
                Color.ClearValue = rhi::ClearColorValue{ 0.02f, 0.02f, 0.03f, 1.0f };

                const std::array<rhi::ColorAttachmentInfo, 1> Colors{ Color };
                rhi::RenderingInfo Rendering;
                Rendering.Area = rhi::RenderArea{ 0, 0, Task.Width, Task.Height };
                Rendering.Colors = Colors;
                Cmd->beginRendering(Rendering);

                Cmd->setViewports(std::array<rhi::Viewport, 1>{
                    rhi::Viewport{ 0.0f, 0.0f, static_cast<float>(Task.Width), static_cast<float>(Task.Height), 0.0f, 1.0f } });
                Cmd->setScissors(std::array<rhi::RenderArea, 1>{ rhi::RenderArea{ 0, 0, Task.Width, Task.Height } });
                Cmd->bindPipeline(Pipeline);
                const rhi::VertexBufferBinding Binding{ VertexBuffer, 0 };
                Cmd->bindVertexBuffers(0, std::array<rhi::VertexBufferBinding, 1>{ Binding });
                Cmd->draw(3);
                Cmd->endRendering();
            }
            {
                rhi::ImageBarrier ToPresent;
                ToPresent.Image = Swapchain->getImage(Task.ImageIndex);
                ToPresent.Before = rhi::EResourceState::ColorAttachment;
                ToPresent.After = rhi::EResourceState::Present;
                Cmd->imageBarriers(std::array<rhi::ImageBarrier, 1>{ ToPresent });
            }
            Cmd->end();
            ++FramesRecorded;
        } catch (const std::exception &Error) {
            std::fprintf(stderr, "[pictor] 录制失败: %s\n", Error.what());
        }
    }

    uint32_t Slot = 0;
    std::shared_ptr<rhi::RPipeline> Pipeline;
    std::shared_ptr<rhi::RBuffer> VertexBuffer;
    std::mutex Mutex;
    std::condition_variable Condition;
    std::optional<RecordTask> Pending;
    bool Done = false;
    bool Stopping = false;
    std::jthread Worker;
    uint64_t FramesRecorded = 0;
};

[[noreturn]] void fatal(const char *Message) {
    std::fprintf(stderr, "[pictor] 致命错误: %s\n", Message);
    std::exit(1);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        // ------------------------------------------------------------------
        // ① 平台层: GenericPlatform + GenericWindow
        // ------------------------------------------------------------------
        platform::GenericPlatform Platform;
        if (!Platform.init()) {
            fatal("GenericPlatform::init 失败");
        }
        auto Window = Platform.createWindow(platform::WindowDescriptor{ "Pictor — Vulkan Triangle (多线程提交)",
                                                                        static_cast<int>(WindowWidth),
                                                                        static_cast<int>(WindowHeight), true });

        // ------------------------------------------------------------------
        // ② RHI 系统单例: 后端 + 设备 + 交换链 + 帧槽位 + 提交线程
        // ------------------------------------------------------------------
        auto &System = rhi::RhiSystem::self();
        if (!System.initialize(Window->getNativeHandle(), Window->getPixelWidth(),
                               Window->getPixelHeight(), 2 /*frames in flight*/)) {
            fatal("RhiSystem::initialize 失败");
        }
        std::printf("[pictor] Vulkan 后端就绪(多线程提交: 2 录制线程 + RhiThread)\n");

        // ------------------------------------------------------------------
        // ③ 三角形资源(着色器 / 顶点缓冲 / 管线)
        // ------------------------------------------------------------------
        auto &Device = System.device();
        rhi::ShaderDescriptor VsDesc;
        VsDesc.Stage = rhi::EShaderStage_t::Vertex;
        VsDesc.Binary = rhi::ShaderBinary{ rhi::EShaderBinaryFormat::SPIRV, makeSpirv(triangle_vert_spv) };
        VsDesc.EntryPoint = "main";
        auto VertexShader = Device.createShader(VsDesc);

        rhi::ShaderDescriptor PsDesc;
        PsDesc.Stage = rhi::EShaderStage_t::Pixel;
        PsDesc.Binary = rhi::ShaderBinary{ rhi::EShaderBinaryFormat::SPIRV, makeSpirv(triangle_frag_spv) };
        PsDesc.EntryPoint = "main";
        auto PixelShader = Device.createShader(PsDesc);

        rhi::BufferDescriptor VbDesc;
        VbDesc.Size = sizeof(TriangleVertices);
        VbDesc.Usage = rhi::EBufferUsage_t::Vertex;
        VbDesc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        auto VertexBuffer = Device.createBuffer(VbDesc);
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
        auto Pipeline = Device.createGraphicsPipeline(PipeDesc);
        std::printf("[pictor] 管线已创建\n");

        // ------------------------------------------------------------------
        // ④ 录制线程(每槽位一个)
        // ------------------------------------------------------------------
        std::array<Recorder, 2> Recorders;
        for (uint32_t I = 0; I < Recorders.size(); ++I) {
            Recorders[I].start(I, Pipeline, VertexBuffer);
        }

        // ------------------------------------------------------------------
        // ⑤ 主循环
        // ------------------------------------------------------------------
        uint32_t SwapWidth = Window->getPixelWidth();
        uint32_t SwapHeight = Window->getPixelHeight();
        bool Running = true;
        while (Running) {
            if (!Window->pollEvents()) {
                Running = false;
                break;
            }
            if (Window->wasResized()) {
                Window->clearResizedFlag();
                const uint32_t W = Window->getPixelWidth();
                const uint32_t H = Window->getPixelHeight();
                if (W > 0 && H > 0) {
                    System.onResize(W, H);
                    SwapWidth = W;
                    SwapHeight = H;
                }
                continue;
            }

            // 主线程: 等待槽位 fence → acquire
            auto Slot = System.beginFrame();
            if (!Slot) {
                continue;
            }

            // 派发录制 → 等待完成 → move 提交到 RhiThread
            Recorders[Slot->Index].assign(Slot->ImageIndex, SwapWidth, SwapHeight);
            Recorders[Slot->Index].waitDone();
            System.submitFrame(*Slot);
        }

        // ------------------------------------------------------------------
        // ⑥ 收尾
        // ------------------------------------------------------------------
        for (auto &Recorder : Recorders) {
            Recorder.stop();
        }
        System.shutdown();
        std::printf("[pictor] 正常退出\n");
        return 0;
    } catch (const std::exception &Error) {
        std::fprintf(stderr, "[pictor] 异常: %s\n", Error.what());
        return 1;
    }
}
