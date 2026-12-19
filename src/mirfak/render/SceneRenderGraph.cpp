// SceneRenderGraph.cpp — 帧图编排(几何 + 调试线 + UI → backbuffer)实现
// ============================================================================
//
// [backbuffer 导入约定(重要)]
//   SceneRenderGraph::build() 内部第一行 createTexture 导入 backbuffer:
//     External = (View.BackbufferImage != null), Imported = View.BackbufferImage,
//     尺寸/格式取 View.Width/Height/BackbufferFormat, Usage = Target。
//   RenderService / OfflineSession 不得再对同一图像 createTexture(同一 RImage
//   双重导入会在 RDG 侧形成两个资源条目)。View.BackbufferImage 为空时退化
//   为瞬态纹理(离屏路径理论上总由 OfflineSession 提供图像)。
//
// [Pass 结构]
//   geometry    颜色 = backbuffer(首帧 Clear / 后续 Load), 深度 = 瞬态 D32
//               (Load=Clear 0→1, Store=DontCare); scene_unlit + 帧 UBO +
//               每对象 push constants(80B)。
//   debug_lines 可选(Debug 非空): 同 backbuffer Load=Load 不清屏, 深度
//               Load=Load(深度测试); LineList 拓扑、双面; 顶点 = DebugLine
//               展开成 VertexPositionNormalColor 对写入每帧槽位调试 VB。
//   ui          可选(prepare 成功): backbuffer Load=Load, 无深度附件;
//               Backend->ui().record() 录制 ui_rect(alpha 混合)。
//
// [计划缓存兼容性]
//   执行回调只捕获 SceneRenderGraph*(Impl), 每帧数据经 Impl->Build(构建期
//   上下文)读取 —— build() 在 compile/execute 之前更新它, 因此 RdgPlan 可
//   跨帧缓存复用而不会读到过期帧数据。
//
// [后续里程碑]
//   阴影级联/大气/粒子/后处理 Pass 经 IScenePass 注册表挂入(在 geometry 与
//   ui 之间按序插入); 届时帧 UBO 升级为场景级共享 UBO, 光照/阴影参数改由
//   专用 UBO 承载。v1 光照走 scene_unlit 的帧级 UBO(单主光近似)。

#include <mirfak/render/SceneRenderGraph.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/render/SceneShaderLayout.hpp>
#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/scene/Primitives.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>
#include <mirfak/ui/UI.hpp>
#include <mirfak/ui/UIRenderer.hpp>

#include <infra/logger/Logger.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pictor::mirfak::render {

DECLARE_LOG_CATEGORY(LogSceneGraph, "#E67E22");

namespace {

constexpr uint64_t FrameUboBytes = sizeof(SceneFrameUniforms);   // 128
constexpr uint32_t SceneVertexStride = sizeof(scene::VertexPositionNormalColor);   // 40

} // namespace

struct SceneRenderGraph::Impl
{
    RenderBackend* Backend{nullptr};
    RenderSettings Settings;

    // ---- 每帧构建上下文(执行回调经此读取; 计划缓存兼容的关键) ----
    struct BuildContext
    {
        FrameView                View;
        scene::RenderScene const* Scene{nullptr};
        scene::DebugDrawList const* DebugLines{nullptr};
        ui::UIDrawList const*    UiDrawList{nullptr};
        bool                     ReuseUiBuffers{false};
    } Build;

    // ---- 每帧槽位 ring(槽位 fence 退休保证可安全覆写) ----
    struct FrameUboSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        std::shared_ptr<rhi::RBindGroup> BindGroup;
    };
    std::vector<FrameUboSlot> FrameUboRing;

    struct DebugVbSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
    };
    std::vector<DebugVbSlot> DebugVbRing;

    // ---- 管线缓存(按 backbuffer 格式) ----
    std::unordered_map<uint32_t, std::shared_ptr<rhi::RPipeline>> ScenePipelineCache;
    std::unordered_map<uint32_t, std::shared_ptr<rhi::RPipeline>> DebugPipelineCache;

    // 几何/调试管线共享的布局(set0 = 帧 UBO 128B, push = 顶点 80B):
    // 两管线用同一布局对象, 槽位 bind group 无需按管线反复重建。
    std::shared_ptr<rhi::RBindGroupLayout> Set0Layout;
    std::shared_ptr<rhi::RPipelineLayout>  PipelineLayout;

    explicit Impl(RenderBackend& InBackend)
        : Backend(&InBackend)
    {
    }

    // ========================================================================
    // 布局与管线
    // ========================================================================

    /** @brief set0(UBO 128B, Vertex|Pixel)+ push range(Vertex, 0, 80)。 */
    bool ensureSharedLayout()
    {
        if (PipelineLayout && Set0Layout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            0,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
            {},
        });
        BglDesc.DebugName = "scene_set0_frame_ubo";
        auto Bgl = Device.createBindGroupLayout(BglDesc);
        if (!Bgl) {
            LOG_ERROR(LogSceneGraph, "set0 布局创建失败");
            return false;
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {Bgl};
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            0,
            static_cast<uint32_t>(sizeof(SceneObjectPush)),
        });
        LayoutDesc.DebugName = "scene_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "管线布局创建失败");
            return false;
        }

        Set0Layout = std::move(Bgl);
        PipelineLayout = std::move(Layout);
        return true;
    }

    std::shared_ptr<rhi::RPipeline> createPipeline(rhi::EFormat Format,
                                                   rhi::EPrimitiveTopology Topology,
                                                   rhi::ECullMode Cull,
                                                   std::string_view DebugName)
    {
        if (!ensureSharedLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::SceneUnlitShader, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, shaders::SceneUnlitShader, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            LOG_ERROR(LogSceneGraph, "scene_unlit 着色器缺失, 管线创建中止");
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = PipelineLayout;
        Desc.Rendering.ColorFormats[0] = Format;
        Desc.Rendering.ColorAttachmentCount = 1;
        Desc.Rendering.DepthFormat = rhi::EFormat::D32_Float;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        rhi::PipelineShaderStage VsStage;
        VsStage.Shader = Vs;
        rhi::PipelineShaderStage PsStage;
        PsStage.Shader = Ps;
        Desc.Vertex = VsStage;
        Desc.Pixel = PsStage;
        // 顶点布局: VertexPositionNormalColor(位置 0/12, 法线 12/12, 颜色 24/16)。
        Desc.VertexInput.Buffers = {rhi::VertexBufferLayout{0, SceneVertexStride, rhi::EVertexInputRate::PerVertex}};
        Desc.VertexInput.Attributes = {
            rhi::VertexAttribute{0, 0, 0, rhi::EVertexFormat::Float3},
            rhi::VertexAttribute{1, 0, 12, rhi::EVertexFormat::Float3},
            rhi::VertexAttribute{2, 0, 24, rhi::EVertexFormat::Float4},
        };
        Desc.InputAssembly.Topology = Topology;
        Desc.Rasterizer.Cull = Cull;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::CounterClockwise;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = std::string(DebugName);
        auto Pipeline = Device.createGraphicsPipeline(Desc);
        if (!Pipeline) {
            LOG_ERROR(LogSceneGraph, "{} 管线创建失败(格式 {})", DebugName, static_cast<uint32_t>(Format));
        }
        return Pipeline;
    }

    std::shared_ptr<rhi::RPipeline> ensureScenePipeline(rhi::EFormat Format)
    {
        uint32_t const Key = static_cast<uint32_t>(Format);
        auto It = ScenePipelineCache.find(Key);
        if (It != ScenePipelineCache.end()) {
            return It->second;
        }
        auto Pipeline = createPipeline(Format, rhi::EPrimitiveTopology::TriangleList,
                                       rhi::ECullMode::Back, "scene_unlit_pipeline");
        if (Pipeline) {
            ScenePipelineCache.emplace(Key, Pipeline);
        }
        return Pipeline;
    }

    std::shared_ptr<rhi::RPipeline> ensureDebugPipeline(rhi::EFormat Format)
    {
        uint32_t const Key = static_cast<uint32_t>(Format);
        auto It = DebugPipelineCache.find(Key);
        if (It != DebugPipelineCache.end()) {
            return It->second;
        }
        auto Pipeline = createPipeline(Format, rhi::EPrimitiveTopology::LineList,
                                       rhi::ECullMode::None, "scene_debug_pipeline");
        if (Pipeline) {
            DebugPipelineCache.emplace(Key, Pipeline);
        }
        return Pipeline;
    }

    // ========================================================================
    // 帧级 ring 资源
    // ========================================================================

    FrameUboSlot& ensureFrameUbo(uint32_t Slot)
    {
        if (Slot >= FrameUboRing.size()) {
            FrameUboRing.resize(Slot + 1);
        }
        FrameUboSlot& S = FrameUboRing[Slot];
        if (S.Buffer) {
            return S;
        }
        rhi::BufferDescriptor Desc;
        Desc.Size = FrameUboBytes;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
        Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName = "scene_frame_ubo";
        S.Buffer = Backend->device().createBuffer(Desc);
        if (S.Buffer) {
            S.Mapped = static_cast<uint8_t*>(S.Buffer->map(0, FrameUboBytes));
        } else {
            LOG_ERROR(LogSceneGraph, "帧 UBO 创建失败(槽位 {})", Slot);
        }
        return S;
    }

    DebugVbSlot& ensureDebugVb(uint32_t Slot, uint64_t Bytes)
    {
        if (Slot >= DebugVbRing.size()) {
            DebugVbRing.resize(Slot + 1);
        }
        DebugVbSlot& S = DebugVbRing[Slot];
        if (S.Buffer && S.Capacity >= Bytes) {
            return S;
        }
        uint64_t const NewCapacity = std::max<uint64_t>(S.Capacity * 2, Bytes);
        rhi::BufferDescriptor Desc;
        Desc.Size = NewCapacity;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Vertex);
        Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName = "scene_debug_vb";
        auto NewBuffer = Backend->device().createBuffer(Desc);
        if (!NewBuffer) {
            LOG_ERROR(LogSceneGraph, "调试 VB 创建失败(槽位 {})", Slot);
            return S;
        }
        // 旧缓冲引用计数交还(槽位 fence 保证其使用已退休)。
        S.Buffer = std::move(NewBuffer);
        S.Mapped = static_cast<uint8_t*>(S.Buffer->map(0, NewCapacity));
        S.Capacity = NewCapacity;
        return S;
    }

    std::shared_ptr<rhi::RBindGroup> ensureFrameBindGroup(FrameUboSlot& S)
    {
        if (!ensureSharedLayout() || !S.Buffer) {
            return nullptr;
        }
        if (S.BindGroup && S.BindGroup->getLayout() == Set0Layout) {
            return S.BindGroup;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = Set0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{S.Buffer, 0, FrameUboBytes}});
        Desc.DebugName = "scene_frame_bindgroup";
        S.BindGroup = Backend->device().createBindGroup(Desc);
        if (!S.BindGroup) {
            LOG_ERROR(LogSceneGraph, "帧 bind group 创建失败");
        }
        return S.BindGroup;
    }

    // ========================================================================
    // 帧 UBO 内容(单主光近似)
    // ========================================================================

    void writeFrameUniforms(FrameView const& View, scene::RenderScene const& Scene, uint8_t* Dst)
    {
        SceneFrameUniforms U{};
        float const Aspect = View.Height > 0
                                 ? static_cast<float>(View.Width) / static_cast<float>(View.Height)
                                 : 1.0f;
        storeMat4ColumnMajor(Scene.camera().viewProj(Aspect), U.ViewProj);

        U.CameraPos = {Scene.camera().Position.x(), Scene.camera().Position.y(),
                       Scene.camera().Position.z(), 1.0f};

        // 主光: 第一个 Directional; 无光 → 固定默认方向/颜色。
        scene::LightComponent const* Key = nullptr;
        for (scene::LightComponent const& L : Scene.lights()) {
            if (L.Type == scene::ELightType::Directional) {
                Key = &L;
                break;
            }
        }
        if (Key != nullptr) {
            infra::Vec3f const Dir = Key->Direction.normalized(infra::Vec3f{0.3f, 1.0f, 0.2f});
            U.LightDir = {Dir.x(), Dir.y(), Dir.z(), 0.0f};
            U.LightColor = {Key->Color.r() * Key->Intensity,
                            Key->Color.g() * Key->Intensity,
                            Key->Color.b() * Key->Intensity, 1.0f};
        } else {
            infra::Vec3f Dir{0.3f, 1.0f, 0.2f};
            Dir.normalize();
            U.LightDir = {Dir.x(), Dir.y(), Dir.z(), 0.0f};
            U.LightColor = {0.6f, 0.6f, 0.6f, 1.0f};
        }
        U.Ambient = {0.15f, 0.15f, 0.18f, 0.0f};

        std::memcpy(Dst, &U, sizeof(U));
    }

    // ========================================================================
    // Pass 录制(执行器回调; 屏障已由 RDG 插入)
    // ========================================================================

    void recordGeometry(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.Scene) {
            return;
        }
        FrameView const& View = B.View;

        FrameUboSlot& Ubo = ensureFrameUbo(View.FrameSlot);
        std::shared_ptr<rhi::RPipeline> Pipeline = ensureScenePipeline(View.BackbufferFormat);
        std::shared_ptr<rhi::RBindGroup> BindGroup = ensureFrameBindGroup(Ubo);
        if (!Pipeline || !BindGroup || !Ubo.Mapped) {
            return;
        }

        writeFrameUniforms(View, *B.Scene, Ubo.Mapped);

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(PipelineLayout, 0, Groups);

        for (scene::MeshComponent const& Mesh : B.Scene->meshes()) {
            scene::GpuMesh const* Gpu = Backend->meshes().get(Mesh.Mesh);
            if (!Gpu || !Gpu->VertexBuffer) {
                continue;   // 未注册/未上传的网格跳过
            }

            SceneObjectPush Push{};
            storeMat4ColumnMajor(Mesh.LocalToWorld.toMatrix(), Push.Model);
            Push.BaseColor = Mesh.BaseColor;

            CommandList.pushConstants(PipelineLayout,
                              infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
                              0,
                              std::span<std::byte const>{
                                  reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
            std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
                rhi::VertexBufferBinding{Gpu->VertexBuffer, 0}};
            CommandList.bindVertexBuffers(0, VertexBuffers);
            if (Gpu->Indexed && Gpu->IndexBuffer) {
                CommandList.bindIndexBuffer(Gpu->IndexBuffer, 0, rhi::EIndexFormat::UInt32);
                CommandList.drawIndexed(Gpu->IndexCount, 1, 0, 0, 0);
            } else {
                CommandList.draw(Gpu->VertexCount, 1, 0, 0);
            }
        }
    }

    void recordDebugLines(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.DebugLines || B.DebugLines->lines().empty()) {
            return;
        }
        auto const& Lines = B.DebugLines->lines();
        uint64_t const Bytes = static_cast<uint64_t>(Lines.size()) * 2 * sizeof(scene::VertexPositionNormalColor);

        DebugVbSlot& Vb = ensureDebugVb(B.View.FrameSlot, Bytes);
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RPipeline> Pipeline = ensureDebugPipeline(B.View.BackbufferFormat);
        std::shared_ptr<rhi::RBindGroup> BindGroup = ensureFrameBindGroup(Ubo);
        if (!Pipeline || !BindGroup || !Vb.Mapped || !Vb.Buffer) {
            return;
        }

        // DebugLine → VertexPositionNormalColor 顶点对(法线恒 0 → 着色器走环境光 = 顶点色)。
        auto* Out = reinterpret_cast<scene::VertexPositionNormalColor*>(Vb.Mapped);
        for (scene::DebugLine const& L : Lines) {
            scene::VertexPositionNormalColor& V0 = Out[0];
            scene::VertexPositionNormalColor& V1 = Out[1];
            V0.PositionX = L.From.x(); V0.PositionY = L.From.y(); V0.PositionZ = L.From.z();
            V0.NormalX = 0.0f; V0.NormalY = 0.0f; V0.NormalZ = 0.0f;
            V0.R = L.Color.r(); V0.G = L.Color.g(); V0.B = L.Color.b(); V0.A = L.Color.a();
            V1.PositionX = L.To.x(); V1.PositionY = L.To.y(); V1.PositionZ = L.To.z();
            V1.NormalX = 0.0f; V1.NormalY = 0.0f; V1.NormalZ = 0.0f;
            V1.R = L.Color.r(); V1.G = L.Color.g(); V1.B = L.Color.b(); V1.A = L.Color.a();
            Out += 2;
        }

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(PipelineLayout, 0, Groups);

        // 调试线模型矩阵 = 单位阵(顶点已是世界空间), 基色 = 白(顶点色直通)。
        SceneObjectPush Push{};
        storeMat4ColumnMajor(infra::Mat4f::identity(), Push.Model);
        Push.BaseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        CommandList.pushConstants(PipelineLayout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
                          0,
                          std::span<std::byte const>{
                              reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{Vb.Buffer, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);
        CommandList.draw(static_cast<uint32_t>(Lines.size() * 2), 1, 0, 0);
    }

    void recordUi(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.UiDrawList) {
            return;
        }
        Backend->ui().record(Ctx.CommandList, B.View.Width, B.View.Height,
                             B.View.LogicalWidth, B.View.LogicalHeight,
                             B.View.BackbufferFormat);
    }
};

SceneRenderGraph::SceneRenderGraph(RenderBackend& InBackend)
    // 注: 成员 Impl 与嵌套类型 Impl 同名(头文件契约冻结), 经 decltype 取类型。
    : Impl(std::make_unique<decltype(Impl)::element_type>(InBackend))
    , Backend(&InBackend)
{
}

SceneRenderGraph::~SceneRenderGraph() = default;

void SceneRenderGraph::setSettings(RenderSettings const& InSettings) noexcept
{
    Settings = InSettings;
    Impl->Settings = InSettings;
}

void SceneRenderGraph::build(rdg::RDG& Graph, FrameView const& View,
                             scene::RenderScene const& Scene,
                             scene::DebugDrawList const* DebugLines,
                             ui::UIDrawList const* UiDrawList, bool ReuseUiBuffers)
{
    // 更新每帧构建上下文: 执行回调只经 Impl 读取, RdgPlan 可跨帧缓存复用。
    Impl->Build.View = View;
    Impl->Build.Scene = &Scene;
    Impl->Build.DebugLines = DebugLines;
    Impl->Build.UiDrawList = UiDrawList;
    Impl->Build.ReuseUiBuffers = ReuseUiBuffers;

    // ---- backbuffer 导入(约定: 由本函数负责; 见文件头注释) ----
    rdg::TextureDesc BackbufferDesc;
    BackbufferDesc.Format = View.BackbufferFormat;
    BackbufferDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target);
    BackbufferDesc.Width = View.Width;
    BackbufferDesc.Height = View.Height;
    BackbufferDesc.Transient = !View.BackbufferImage;                    // 无图像 → 瞬态兜底
    BackbufferDesc.External = static_cast<bool>(View.BackbufferImage);
    BackbufferDesc.Imported = View.BackbufferImage;
    BackbufferDesc.Name = "backbuffer";
    rdg::ResourceId const Backbuffer = Graph.createTexture(BackbufferDesc);

    // ---- 深度(瞬态, 仅几何/调试 Pass 使用) ----
    rdg::TextureDesc DepthDesc;
    DepthDesc.Format = rhi::EFormat::D32_Float;
    DepthDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::DepthStencil);
    DepthDesc.Width = View.Width;
    DepthDesc.Height = View.Height;
    DepthDesc.Transient = true;
    DepthDesc.Name = "depth";
    rdg::ResourceId const Depth = Graph.createTexture(DepthDesc);

    // ---- UI 上传(在 build 内、执行器之外完成; 与录制同线程) ----
    // 多列表/多窗口为后续里程碑(v1 单列表)。
    bool const DrawUi = UiDrawList != nullptr && Backend->ui().prepare(*UiDrawList, ReuseUiBuffers);
    // ---- 几何 Pass ----
    std::array<rdg::RenderTargetDesc, 1> const GeometryColors{
        rdg::RenderTargetDesc{
            Backbuffer,
            View.ClearBackbuffer ? rhi::ELoadOp::Clear : rhi::ELoadOp::Load,
            rhi::EStoreOp::Store,
            View.ClearBackbuffer ? std::optional<rhi::ClearColorValue>{View.ClearColor} : std::nullopt,
        },
    };
    rdg::DepthTargetDesc GeometryDepth;
    GeometryDepth.Resource = Depth;
    GeometryDepth.ReadOnly = false;
    GeometryDepth.Load = rhi::ELoadOp::Clear;
    GeometryDepth.Store = rhi::EStoreOp::DontCare;   // 深度仅本 Pass 消费
    GeometryDepth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
    [[maybe_unused]] rdg::PassId const GeometryPass = Graph.addRenderPass(
        "geometry", GeometryColors, GeometryDepth,
        [this](rdg::PassContext& Ctx) { Impl->recordGeometry(Ctx); });

    // ---- 调试线 Pass(可选) ----
    if (DebugLines != nullptr && !DebugLines->lines().empty()) {
        std::array<rdg::RenderTargetDesc, 1> const DebugColors{
            rdg::RenderTargetDesc{Backbuffer, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        rdg::DepthTargetDesc DebugDepth;
        DebugDepth.Resource = Depth;
        DebugDepth.ReadOnly = false;
        DebugDepth.Load = rhi::ELoadOp::Load;        // 深度测试需要既有深度
        DebugDepth.Store = rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const DebugPass = Graph.addRenderPass(
            "debug_lines", DebugColors, DebugDepth,
            [this](rdg::PassContext& Ctx) { Impl->recordDebugLines(Ctx); });
    }

    // ---- UI Pass(可选; 无深度附件, UI 自管 alpha 混合) ----
    if (DrawUi) {
        std::array<rdg::RenderTargetDesc, 1> const UiColors{
            rdg::RenderTargetDesc{Backbuffer, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        [[maybe_unused]] rdg::PassId const UiPass = Graph.addRenderPass(
            "ui", UiColors, std::nullopt,
            [this](rdg::PassContext& Ctx) { Impl->recordUi(Ctx); });
    }

    // 后续里程碑: 阴影级联/大气/粒子/后处理经 IScenePass 注册表在 geometry
    // 与 ui 之间按序挂入; 帧 UBO 升级为场景级共享 UBO。
}

void SceneRenderGraph::invalidateDeviceResources() noexcept
{
    Impl->ScenePipelineCache.clear();
    Impl->DebugPipelineCache.clear();
    Impl->Set0Layout.reset();
    Impl->PipelineLayout.reset();
    Impl->FrameUboRing.clear();
    Impl->DebugVbRing.clear();
}

} // namespace pictor::mirfak::render
