// SceneRenderGraph.cpp — 帧图编排(Pass 注册表 + 场景级共享 UBO)实现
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
// [Pass 结构(注册序, 见 IScenePass.hpp)]
//   shadow      可选(首个预算内 CastShadow 方向光): 无颜色, 深度 = D16 阴影图
//               (Load=Clear 1.0, Store=Store); scene_depth 管线 + 每对象
//               push(80B); CastShadow 网格 draw(共享池 firstIndex/vertexOffset);
//               depth bias(Constant=1.25 Slope=1.0)为静态管线状态。光 VP =
//               场景世界 AABB 在光空间的正交包围(±5m 深容差, 写
//               Impl->Build.LightViewProj)。
//   cull_clear  帧首清零(copy): fillBuffer 整段 DrawArgs=0 + CountBuffer=0 ——
//               零 args(indexCount=0)的 indirect draw 为 no-op, 使"读回计数
//               超过本帧实际可见数"的陈旧槽位无害。
//   cull        GPU 视锥剔除(compute, cull.comp): 实例 SSBO + per-mesh 常量
//               SSBO → 球-视锥 6 平面测试 → atomicAdd 压缩写 DrawArgs +
//               CountBuffer。
//   cluster     前向+灯光聚类(compute, cluster.comp): 16×16 tile × 64 对数
//               Z 切片; 点光球-cluster AABB 求交 → 每 cluster 独占段光列表。
//   geometry    SceneColor(RGBA16F, Load=Clear = View.ClearColor)+ Depth(D32);
//               scene_unlit + set0 共享 UBO(binding0 帧常量 256B / binding1
//               灯光数组 7184B / binding2 阴影组合采样器)+ set1(实例 SSBO +
//               cluster 缓冲); 索引网格 = drawIndexedIndirect(args, i×20) ×
//               上一帧读回计数(首帧 0 跳过), 非索引网格 = CPU 直绘
//               (firstInstance = 实例 SSBO 槽); 阴影启用时 ShadowMap 以
//               ShaderReadOnly read(RDG 自动插入 DepthWrite→ShaderReadOnly 屏障)。
//   debug_lines 可选: SceneColor/Depth Load=Load(现状平移), scene_line 管线
//               (旧 scene_unlit 内容照搬: push Model/BaseColor, 无 SSBO/聚类)。
//   count_readback  copy: CountBuffer → 每帧槽位 4B GPUToCPU 读回(帧 N 复制,
//               槽位复用帧读取 —— 与时间戳异步读回同模式; 延迟 1 帧)。
//   atmosphere/particle  渲染实现挂点 stub(注册但不产出 Pass)。
//   bloom       Post.Bloom: bright(SceneColor→BloomA, soft-knee)→ 9-tap
//               高斯 blur H(BloomA→BloomB)/ blur V(BloomB→BloomA, 半分辨率
//               ping-pong)→ composite(SceneColor + BloomA×Strength →
//               backbuffer, ClearBackbuffer 时 Load=Clear)。Bloom 关闭时
//               composite 直通(绑定 SceneColor 自身 + Strength=0)。
//   ui          可选(多列表 prepare 成功): backbuffer Load=Load, 无深度;
//               Backend->ui().record() 录制合并后的全部命令(ui_rect)。
// backbuffer 为外部导入(实时 = 交换链图像; 离线 = 离屏纹理), Present 屏障
// 由调用方(RenderService / OfflineSession)在 execute 之后自行插入。
//
// 场景级共享 UBO: set0 = { 帧常量 256B, 灯光数组 7184B, 阴影组合采样器 }
// (布局契约见 SceneShaderLayout.hpp)。B2 增量:
//   * 实例 SSBO(112B/实例, 每帧槽位 ring CPUToGPU 持久映射, 容量倍增)在
//     build 期拍平填充; per-mesh 常量 SSBO 由 MeshRegistry 注册时维护;
//     网格共享一对 append-only VB/IB 池(几何/阴影 pass 单次绑定)。
//   * cull/cluster 输出(DrawArgs/CountBuffer/ClusterOffsets/LightIndexList)
//     全部为 RDG Transient 缓冲(帧图别名回收)。
// composite 输出到 backbuffer(场景色 RGBA16F → backbuffer, ClearBackbuffer
// 时 Load=Clear); UI Pass 仍在 backbuffer(多列表经 Backend->ui().prepare)。
//
// [计划缓存兼容性(RdgPlan 跨帧复用契约)]
//   执行回调只捕获 Impl 指针, 每帧数据经 Impl->Build(构建期上下文)读取 ——
//   build() 在 compile/execute 之前更新它, 因此 RdgPlan 可跨帧缓存复用而
//   不会读到过期帧数据。Pass 集合随 Settings.Post.Bloom / ShadowEnabled
//   (场景数据)变化 → 构图哈希变化 → 重编, 无需额外处理。
//
// [帧 UBO ring]
//   每槽位两个 CPUToGPU 持久映射缓冲(256B + 7184B)+ 绑定组。W6 起帧 UBO
//   尾部 64B 为 PostProcess 占位段: 每帧写 Settings.PostProcess 快照(数值级,
//   不参与构图哈希), M3 后处理着色器填语义消费; 开关级仍走 setSettings/bump。
//   binding2 的阴影视图执行期才存在(RDG 瞬态视图每帧新建)→ 绑定组缓存键 =
//   (Slot, ShadowView.get()): 键变化才重建, 每帧至多一次/槽位(可优化:
//   阴影图改设备级持久池后按 (Slot, 池内偏移) 缓存)。阴影禁用时 binding2
//   用设备级 1×1 D16 白图(初值 1.0, 上传一次)+ 比较采样器(LessEqual,
//   ClampToBorder, border white → UV 出界比较成功 = 不阴影)。
//
// [后续里程碑]
//   多图阴影/多级联(灯光 UBO 已按 64 盏预留, ShadowViewProj 每盏一份)、
//   紧凑聚类(两级计数)、bindless 实例缓冲、聚光锥角(Spot)为后续扩展点。

#include <mirfak/render/SceneRenderGraph.hpp>

#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/render/IScenePass.hpp>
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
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

constexpr uint64_t FrameUboBytes = sizeof(ScenePerFrameUniforms);   // 256
constexpr uint64_t LightsUboBytes = sizeof(SceneLightsUniforms);    // 7184
constexpr uint32_t SceneVertexStride = sizeof(scene::VertexPositionNormalColor);   // 40
constexpr uint64_t SceneInstanceStride = sizeof(SceneInstanceData); // 112
constexpr uint64_t SceneDrawArgsStride = sizeof(SceneDrawIndexedIndirectCommand); // 20
// GPU 剔除实例数上限(评审修复): DrawArgs 缓冲按固定上限分配 —— 实例数不
// 参与构图哈希(此前 Size = InstanceCount×20 入哈希 → 实例增减每帧重编 +
// 材质化缓存击穿, 与 5fps 根因同模式); 超出上限的实例不参与 GPU 剔除。
constexpr uint32_t MaxGpuCullInstances = 4096;
constexpr uint64_t CullCountBytes = 4;                              // count 读回
constexpr uint32_t CullThreadGroupSize = 64;                        // cull/cluster 每线程组
constexpr uint32_t ClusterOffsetStride = sizeof(uint32_t);          // 4
constexpr uint32_t ClusterLightIndexStride = sizeof(uint32_t);      // 4

/** @brief 阴影深度偏置(经 setDepthBias; 与管线静态状态一致)。 */
constexpr float ShadowDepthBiasConstant = 1.25f;
constexpr float ShadowDepthBiasSlope = 1.0f;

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
        std::span<ui::UIDrawList const> UILists{};   // build 期间有效(执行期经 UIPrepared)
        bool                     UIPrepared{false};
        // 每帧数据(build 构建期写入, 执行回调只读):
        bool                     ShadowEnabled{false};
        bool                     BloomEnabled{false};
        std::array<float, 16>    LightViewProj{};    // 阴影光 VP(1 级联)
        uint32_t                 ShadowLightIndex{~0u};
        uint32_t                 ShadowMapSize{2048};
        rdg::ResourceId          SceneColor{rdg::InvalidId};
        rdg::ResourceId          Depth{rdg::InvalidId};
        rdg::ResourceId          ShadowMap{rdg::InvalidId};
        rdg::ResourceId          BloomA{rdg::InvalidId};
        rdg::ResourceId          BloomB{rdg::InvalidId};
        // ---- B2: GPU 剔除 / 前向+聚类每帧数据 ----
        // 实例拍平(非索引实例保留在 SSBO 但走 CPU 直绘; 间接绘制只引用索引实例)。
        struct CpuInstance
        {
            uint32_t SsboIndex{0};       // 实例 SSBO 槽位
            uint32_t VertexCount{0};
            uint32_t VertexOffset{0};    // 共享 VB 池内偏移(顶点数)
            uint32_t IndexCount{0};      // 索引数(索引网格)
            uint32_t FirstIndex{0};      // 共享 IB 池内首索引
            bool     Indexed{false};
        };
        std::vector<CpuInstance> Instances;
        uint32_t                 InstanceCount{0};
        uint32_t                 PreviousVisibleCount{0};   // 上一帧读回(首帧 0 → 跳过几何)
        bool                     CullClearFailed{false};    // fillBuffer 清零失败 → 本帧跳过 indirect(评审修复)
        rdg::ResourceId          DrawArgs{rdg::InvalidId};       // 5×u32×maxInstances
        rdg::ResourceId          CountBuffer{rdg::InvalidId};    // 1×u32
        rdg::ResourceId          ClusterOffsets{rdg::InvalidId}; // uint/cluster(计数)
        rdg::ResourceId          LightIndexList{rdg::InvalidId}; // clusterCount×32
        uint32_t                 ClusterCount{0};
        uint32_t                 TilesX{0}, TilesY{0};
        std::shared_ptr<rhi::RBuffer> SharedVertexBuffer;   // 共享 VB 池
        std::shared_ptr<rhi::RBuffer> SharedIndexBuffer;    // 共享 IB 池
    } Build;

    // ---- 每帧槽位 ring(槽位 fence 退休保证可安全覆写) ----
    struct FrameUboSlot
    {
        std::shared_ptr<rhi::RBuffer> FrameBuffer;      // 256B
        uint8_t* FrameMapped{nullptr};
        std::shared_ptr<rhi::RBuffer> LightsBuffer;     // 7184B
        uint8_t* LightsMapped{nullptr};
        std::shared_ptr<rhi::RBindGroup> BindGroup;
        uintptr_t BindGroupShadowViewKey{~0ull};        // 缓存键 = ShadowView.get()
        std::shared_ptr<rhi::RBindGroup> ShadowBindGroup;   // 阴影 pass 专用(binding1 lights UBO)
        std::shared_ptr<rhi::RBindGroup> CullSet0Group;     // cull compute set0(帧 UBO)
        std::shared_ptr<rhi::RBindGroup> ClusterSet0Group;  // cluster compute set0(帧+灯光 UBO)
    };
    std::vector<FrameUboSlot> FrameUboRing;

    struct DebugVbSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
    };
    std::vector<DebugVbSlot> DebugVbRing;

    // ---- 实例 SSBO ring(Storage, CPUToGPU 持久映射, 容量倍增; 同调试 VB) ----
    struct InstanceSsbSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        uint64_t Capacity{0};
    };
    std::vector<InstanceSsbSlot> InstanceSsbRing;

    // ---- cull count 异步读回(4B/槽位, GPUToCPU): 帧 N 复制 → 槽位复用帧
    //      读取(与时间戳读回同模式; 离线 MaxFramesInFlight=1 时延迟恰 1 帧) ----
    struct CountReadbackSlot
    {
        std::shared_ptr<rhi::RBuffer> Buffer;
        uint8_t* Mapped{nullptr};
        bool Pending{false};    // 缓冲持有已录制的复制, 待 CPU 读取
    };
    std::vector<CountReadbackSlot> CountReadbackRing;

    // ---- 管线缓存 ----
    std::shared_ptr<rhi::RPipeline> ScenePipeline;    // SceneColor RGBA16F + D32(固定签名)
    std::shared_ptr<rhi::RPipeline> DebugPipeline;    // 同上(LineList)
    std::shared_ptr<rhi::RPipeline> ShadowPipeline;   // D16 深度前级
    std::shared_ptr<rhi::RPipeline> BloomBrightPipeline;   // RGBA16F
    std::shared_ptr<rhi::RPipeline> BloomBlurPipeline;     // RGBA16F
    std::unordered_map<uint32_t, std::shared_ptr<rhi::RPipeline>> CompositePipelineCache;   // 按 backbuffer 格式
    std::shared_ptr<rhi::RPipeline> CullPipeline;     // cull compute
    std::shared_ptr<rhi::RPipeline> ClusterPipeline;  // cluster compute

    // 几何/调试/阴影管线共享的布局(set0 = 帧 UBO 256B + 灯光 UBO 7184B +
    // 阴影 CIS, push = 顶点 80B); 调试与阴影管线用同一布局对象, 槽位 bind
    // group 无需按管线反复重建。阴影管线只用 push(不绑 set0)。
    std::shared_ptr<rhi::RBindGroupLayout> Set0Layout;
    std::shared_ptr<rhi::RPipelineLayout>  PipelineLayout;

    // 阴影深度前级专用布局: set0 仅 binding1(灯光 UBO, Vertex)。阴影 pass 把
    // 阴影图同时用作深度附件与采样源, 不能共用含 binding2(CIS)的共享布局,
    // 否则会构成深度附件 ↔ 采样布局冲突(反馈环)。
    std::shared_ptr<rhi::RBindGroupLayout> ShadowSet0Layout;
    std::shared_ptr<rhi::RPipelineLayout>  ShadowPipelineLayout;

    // 几何管线 set1(实例 SSBO + cluster 缓冲)与布局(set0 + set1, 无 push)。
    std::shared_ptr<rhi::RBindGroupLayout> SceneSet1Layout;
    std::shared_ptr<rhi::RPipelineLayout>  GeometryPipelineLayout;

    // cull compute 布局(set0 = 帧 UBO; set1 = 实例/网格常量/args/count SSBO;
    // push 16B)与 cluster compute 布局(set0 = 帧+灯光 UBO; set1 = cluster SSBO)。
    std::shared_ptr<rhi::RBindGroupLayout> CullSet0Layout;
    std::shared_ptr<rhi::RBindGroupLayout> CullSet1Layout;
    std::shared_ptr<rhi::RPipelineLayout>  CullPipelineLayout;
    std::shared_ptr<rhi::RBindGroupLayout> ClusterSet0Layout;
    std::shared_ptr<rhi::RBindGroupLayout> ClusterSet1Layout;
    std::shared_ptr<rhi::RPipelineLayout>  ClusterPipelineLayout;

    // 阴影预算日志(超预算仅提示一次; setSettings 时复位)。
    bool ShadowBudgetLogged{false};
    bool FillBufferFailedLogged{false};
    bool InstanceBudgetLogged{false};   // GPU 剔除实例数超上限(一次性告警)

    // Bloom 管线共享布局(set0 = binding0/binding1 CIS, push = 像素 32B:
    // bright/composite 用前 16B, blur 用满 32B)。
    std::shared_ptr<rhi::RBindGroupLayout> BloomSet0Layout;
    std::shared_ptr<rhi::RPipelineLayout>  BloomPipelineLayout;
    std::shared_ptr<rhi::RSampler>         BloomLinearSampler;   // Linear + ClampToEdge(全屏采样)

    // ---- 阴影白图(设备级, 1×1 D16 值 1.0; 禁用阴影时 binding2 用它) ----
    std::shared_ptr<rhi::RImage>      ShadowWhiteImage;
    std::shared_ptr<rhi::RImageView>  ShadowWhiteView;
    std::shared_ptr<rhi::RSampler>    ShadowCompareSampler;   // LessEqual + ClampToBorder(白)
    // 白图上传改为帧内录制(评审 2026-12-23): 旧直提提交(独立命令列表 +
    // Queue->submit + Fence->wait)与 RhiThread 的帧提交并发使用同一 VkQueue
    // (getQueue 返回的 VulkanQueue 包装实例各自持锁, 锁不互斥) → 校验层
    // vkQueueSubmit2 THREADING ERROR. 现在 ensureShadowWhite 只备资源并置
    // WhiteUploadPending, WhiteUploadPass 在首帧命令流中录制 barrier+copy,
    // 随 RhiThread 帧提交统一执行.
    std::shared_ptr<rhi::RBuffer>     ShadowWhiteStaging;     // 2 字节 0xFFFF(持久映射)
    bool                              WhiteUploadPending{false};

    // ---- Bloom 绑定组缓存(执行期视图每帧新建 → build 每帧清零, 无跨帧增长;
    //      键 = 两个视图指针; 绑定组持视图引用, 指针不可能被回收复用) ----
    std::vector<std::pair<std::pair<uintptr_t, uintptr_t>, std::shared_ptr<rhi::RBindGroup>>> BloomBindGroups;

    // ---- set1 绑定组跨帧缓存(2026-12-22 实机 1fps 修复收尾): RDG 瞬态缓冲
    //      现已跨帧复用(见 rdg/RDG.cpp 材质化缓存), 键(缓冲指针元组)跨帧稳定,
    //      命中即复用 —— 消除 cull/cluster/geometry set1 每帧 createBindGroup
    //      的 churn(实测 3 个/帧)。指针键失效后条目残留, invalidateDeviceResources
    //      统一清空(与 CompositePipelineCache 同寿命约定)。 ----
    std::unordered_map<uint64_t, std::shared_ptr<rhi::RBindGroup>> CullSet1Groups;
    std::unordered_map<uint64_t, std::shared_ptr<rhi::RBindGroup>> ClusterSet1Groups;
    std::unordered_map<uint64_t, std::shared_ptr<rhi::RBindGroup>> GeometrySet1Groups;

    // ---- Pass 注册表(注册序: 阴影 → 几何 → 调试 → 大气/粒子 stub → Bloom → UI) ----
    std::vector<std::unique_ptr<IScenePass>> Passes;

    explicit Impl(RenderBackend& InBackend)
        : Backend(&InBackend)
    {
        registerPasses();
    }

    // ========================================================================
    // Pass 注册表条目(嵌套于 Impl: 可访问私有类型; 执行回调只捕获 Impl 指针)
    // ========================================================================

    struct WhiteUploadPass final : IScenePass
    {
        explicit WhiteUploadPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "WhiteUploadPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareWhiteUpload(D); }
        Impl* Owner{nullptr};
    };

    struct ShadowPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit ShadowPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "ShadowPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareShadow(D); }
    };
    struct CullClearPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit CullClearPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "CullClearPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareCullClear(D); }
    };
    struct CullPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit CullPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "CullPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareCull(D); }
    };
    struct ClusterPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit ClusterPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "ClusterPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareCluster(D); }
    };
    struct GeometryPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit GeometryPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "GeometryPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareGeometry(D); }
    };
    struct DebugLinesPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit DebugLinesPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "DebugLinesPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareDebugLines(D); }
    };
    struct CountReadbackPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit CountReadbackPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "CountReadbackPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareCountReadback(D); }
    };
    // 大气散射 Pass stub: 渲染实现为后续里程碑(注册但不产出 Pass)。
    struct AtmospherePass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit AtmospherePass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "AtmospherePass"; }
        void declare(ScenePassDeclare&) override { /* stub: 渲染实现为后续里程碑 */ }
    };
    // 粒子系统 Pass stub: 渲染实现为后续里程碑(注册但不产出 Pass)。
    struct ParticlePass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit ParticlePass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "ParticlePass"; }
        void declare(ScenePassDeclare&) override { /* stub: 渲染实现为后续里程碑 */ }
    };
    struct BloomPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit BloomPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "BloomPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareBloom(D); }
    };
    struct UIPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit UIPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "UIPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareUI(D); }
    };

    void registerPasses()
    {
        Passes.clear();
        Passes.push_back(std::make_unique<WhiteUploadPass>(this));
        Passes.push_back(std::make_unique<ShadowPass>(this));
        Passes.push_back(std::make_unique<CullClearPass>(this));
        Passes.push_back(std::make_unique<CullPass>(this));
        Passes.push_back(std::make_unique<ClusterPass>(this));
        Passes.push_back(std::make_unique<GeometryPass>(this));
        Passes.push_back(std::make_unique<DebugLinesPass>(this));
        Passes.push_back(std::make_unique<CountReadbackPass>(this));
        Passes.push_back(std::make_unique<AtmospherePass>(this));
        Passes.push_back(std::make_unique<ParticlePass>(this));
        Passes.push_back(std::make_unique<BloomPass>(this));
        Passes.push_back(std::make_unique<UIPass>(this));
    }

    // ========================================================================
    // 布局与管线
    // ========================================================================

    /** @brief set0(UBO 256B + UBO 7184B + CIS, Vertex|Pixel)+ push(Vertex, 0, 80)。 */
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
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            1,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            2,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
            {},
        });
        BglDesc.DebugName = "scene_set0";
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

    /** @brief 阴影前级布局: set0(binding1 = 灯光 UBO, Vertex)+ push(Vertex, 0, 80)。 */
    bool ensureShadowLayout()
    {
        if (ShadowPipelineLayout && ShadowSet0Layout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            1,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            {},
        });
        BglDesc.DebugName = "scene_shadow_set0";
        auto Bgl = Device.createBindGroupLayout(BglDesc);
        if (!Bgl) {
            LOG_ERROR(LogSceneGraph, "阴影 set0 布局创建失败");
            return false;
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {Bgl};
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            0,
            static_cast<uint32_t>(sizeof(SceneObjectPush)),
        });
        LayoutDesc.DebugName = "scene_shadow_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "阴影管线布局创建失败");
            return false;
        }

        ShadowSet0Layout = std::move(Bgl);
        ShadowPipelineLayout = std::move(Layout);
        return true;
    }

    /** @brief 几何 set1: binding0 实例 SSBO RO(Vertex)+ binding4/5 cluster 缓冲 RO(Pixel)。 */
    bool ensureSceneSet1Layout()
    {
        if (SceneSet1Layout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            0,
            rhi::EDescriptorType::StorageBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            4,
            rhi::EDescriptorType::StorageBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            5,
            rhi::EDescriptorType::StorageBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.DebugName = "scene_set1";
        auto Bgl = Device.createBindGroupLayout(BglDesc);
        if (!Bgl) {
            LOG_ERROR(LogSceneGraph, "set1 布局创建失败");
            return false;
        }
        SceneSet1Layout = std::move(Bgl);
        return true;
    }

    /** @brief 几何管线布局: set0 共享 + set1(实例 SSBO + cluster), 无 push。 */
    bool ensureGeometryPipelineLayout()
    {
        if (GeometryPipelineLayout) {
            return true;
        }
        if (!ensureSharedLayout() || !ensureSceneSet1Layout()) {
            return false;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {Set0Layout, SceneSet1Layout};
        LayoutDesc.DebugName = "scene_geometry_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "几何管线布局创建失败");
            return false;
        }
        GeometryPipelineLayout = std::move(Layout);
        return true;
    }

    /** @brief cull compute 布局: set0(帧 UBO)+ set1(4×SSBO)+ push(Compute, 16B)。 */
    bool ensureCullLayouts()
    {
        if (CullPipelineLayout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0,
                rhi::EDescriptorType::UniformBuffer,
                1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                {},
            });
            BglDesc.DebugName = "cull_set0";
            auto Bgl = Device.createBindGroupLayout(BglDesc);
            if (!Bgl) {
                LOG_ERROR(LogSceneGraph, "cull set0 布局创建失败");
                return false;
            }
            CullSet0Layout = std::move(Bgl);
        }
        {
            rhi::BindGroupLayoutDescriptor BglDesc;
            for (uint32_t B = 0; B < 4; ++B) {
                BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                    B,
                    rhi::EDescriptorType::StorageBuffer,
                    1,
                    infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                    {},
                });
            }
            BglDesc.DebugName = "cull_set1";
            auto Bgl = Device.createBindGroupLayout(BglDesc);
            if (!Bgl) {
                LOG_ERROR(LogSceneGraph, "cull set1 布局创建失败");
                return false;
            }
            CullSet1Layout = std::move(Bgl);
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {CullSet0Layout, CullSet1Layout};
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
            0,
            static_cast<uint32_t>(sizeof(CullComputePush)),
        });
        LayoutDesc.DebugName = "cull_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "cull 管线布局创建失败");
            return false;
        }
        CullPipelineLayout = std::move(Layout);
        return true;
    }

    /** @brief cluster compute 布局: set0(帧+灯光 UBO)+ set1(2×SSBO), 无 push。 */
    bool ensureClusterLayouts()
    {
        if (ClusterPipelineLayout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0,
                rhi::EDescriptorType::UniformBuffer,
                1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                {},
            });
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                1,
                rhi::EDescriptorType::UniformBuffer,
                1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                {},
            });
            BglDesc.DebugName = "cluster_set0";
            auto Bgl = Device.createBindGroupLayout(BglDesc);
            if (!Bgl) {
                LOG_ERROR(LogSceneGraph, "cluster set0 布局创建失败");
                return false;
            }
            ClusterSet0Layout = std::move(Bgl);
        }
        {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                4,
                rhi::EDescriptorType::StorageBuffer,
                1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                {},
            });
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                5,
                rhi::EDescriptorType::StorageBuffer,
                1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                {},
            });
            BglDesc.DebugName = "cluster_set1";
            auto Bgl = Device.createBindGroupLayout(BglDesc);
            if (!Bgl) {
                LOG_ERROR(LogSceneGraph, "cluster set1 布局创建失败");
                return false;
            }
            ClusterSet1Layout = std::move(Bgl);
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {ClusterSet0Layout, ClusterSet1Layout};
        LayoutDesc.DebugName = "cluster_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "cluster 管线布局创建失败");
            return false;
        }
        ClusterPipelineLayout = std::move(Layout);
        return true;
    }

    /** @brief Bloom 共享布局: set0(binding0/1 CIS, Pixel)+ push(Pixel, 0, 32)。 */
    bool ensureBloomLayout()
    {
        if (BloomPipelineLayout && BloomSet0Layout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            0,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            1,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.DebugName = "bloom_set0";
        auto Bgl = Device.createBindGroupLayout(BglDesc);
        if (!Bgl) {
            LOG_ERROR(LogSceneGraph, "Bloom set0 布局创建失败");
            return false;
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {Bgl};
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            0,
            32,   // bright/composite 用 16B, blur 用满 32B
        });
        LayoutDesc.DebugName = "bloom_pipeline_layout";
        auto Layout = Device.createPipelineLayout(LayoutDesc);
        if (!Layout) {
            LOG_ERROR(LogSceneGraph, "Bloom 管线布局创建失败");
            return false;
        }

        BloomSet0Layout = std::move(Bgl);
        BloomPipelineLayout = std::move(Layout);
        return true;
    }

    std::shared_ptr<rhi::RSampler> ensureBloomLinearSampler()
    {
        if (!BloomLinearSampler) {
            rhi::SamplerDescriptor Desc;
            Desc.MinFilter = rhi::EFilterMode::Linear;
            Desc.MagFilter = rhi::EFilterMode::Linear;
            Desc.MipFilter = rhi::EFilterMode::Linear;
            Desc.AddressU = rhi::ESamplerAddressMode::ClampToEdge;
            Desc.AddressV = rhi::ESamplerAddressMode::ClampToEdge;
            Desc.AddressW = rhi::ESamplerAddressMode::ClampToEdge;
            Desc.MaxAnisotropy = 1.0f;
            Desc.DebugName = "bloom_linear_sampler";
            BloomLinearSampler = Backend->device().createSampler(Desc);
        }
        return BloomLinearSampler;
    }

    struct SceneVertexInput
    {
        void apply(rhi::GraphicsPipelineDescriptor& Desc) const
        {
            // 顶点布局: VertexPositionNormalColor(位置 0/12, 法线 12/12, 颜色 24/16)。
            Desc.VertexInput.Buffers = {rhi::VertexBufferLayout{0, SceneVertexStride, rhi::EVertexInputRate::PerVertex}};
            Desc.VertexInput.Attributes = {
                rhi::VertexAttribute{0, 0, 0, rhi::EVertexFormat::Float3},
                rhi::VertexAttribute{1, 0, 12, rhi::EVertexFormat::Float3},
                rhi::VertexAttribute{2, 0, 24, rhi::EVertexFormat::Float4},
            };
        }
    };

    /** @brief 场景网格管线: SceneColor RGBA16F + D32(set0 共享 + set1 实例/cluster)。 */
    std::shared_ptr<rhi::RPipeline> ensureScenePipeline()
    {
        if (ScenePipeline) {
            return ScenePipeline;
        }
        if (!ensureGeometryPipelineLayout()) {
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
        Desc.Layout = GeometryPipelineLayout;
        Desc.Rendering.ColorFormats[0] = rhi::EFormat::RGBA16_Float;
        Desc.Rendering.ColorAttachmentCount = 1;
        Desc.Rendering.DepthFormat = rhi::EFormat::D32_Float;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};
        Desc.Pixel = {Ps, {}};
        SceneVertexInput{}.apply(Desc);
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::TriangleList;
        Desc.Rasterizer.Cull = rhi::ECullMode::Back;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::CounterClockwise;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = "scene_unlit_pipeline";
        ScenePipeline = Device.createGraphicsPipeline(Desc);
        if (!ScenePipeline) {
            LOG_ERROR(LogSceneGraph, "scene_unlit 管线创建失败");
        }
        return ScenePipeline;
    }

    /** @brief 调试线管线: scene_line(旧 scene_unlit 照搬)+ LineList 双面。 */
    std::shared_ptr<rhi::RPipeline> ensureDebugPipeline()
    {
        if (DebugPipeline) {
            return DebugPipeline;
        }
        if (!ensureSharedLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::SceneLineShader, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, shaders::SceneLineShader, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = PipelineLayout;
        Desc.Rendering.ColorFormats[0] = rhi::EFormat::RGBA16_Float;
        Desc.Rendering.ColorAttachmentCount = 1;
        Desc.Rendering.DepthFormat = rhi::EFormat::D32_Float;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};
        Desc.Pixel = {Ps, {}};
        SceneVertexInput{}.apply(Desc);
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::LineList;
        Desc.Rasterizer.Cull = rhi::ECullMode::None;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::CounterClockwise;
        // 调试线常与几何共面(如地面网格): 深度相等时产生逐像素深度争夺
        // (线与面插值深度差落在浮点末位, 部分像素被剔除)。负常量偏移把线
        // 稳定拉近(D32 下 -1000 × 2^-23 ≈ -1.2e-4), 保证覆盖绘制可见。
        Desc.Rasterizer.DepthBiasEnable = true;
        Desc.Rasterizer.DepthBiasConstant = -1000.0f;
        Desc.Rasterizer.DepthBiasClamp = 0.0f;
        Desc.Rasterizer.DepthBiasSlope = 0.0f;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = "scene_debug_pipeline";
        DebugPipeline = Device.createGraphicsPipeline(Desc);
        if (!DebugPipeline) {
            LOG_ERROR(LogSceneGraph, "scene_debug 管线创建失败");
        }
        return DebugPipeline;
    }

    /** @brief cull compute 管线(cull.comp; set0 帧 UBO + set1 SSBO + push 16B)。 */
    std::shared_ptr<rhi::RPipeline> ensureCullPipeline()
    {
        if (CullPipeline) {
            return CullPipeline;
        }
        if (!ensureCullLayouts()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Cs = Backend->shaders().get(Device, shaders::CullShader, rhi::EShaderStage_t::Compute);
        if (!Cs) {
            LOG_ERROR(LogSceneGraph, "cull 着色器缺失, 管线创建中止");
            return nullptr;
        }

        rhi::ComputePipelineDescriptor Desc;
        Desc.Layout = CullPipelineLayout;
        Desc.Compute = {Cs, {}};
        Desc.DebugName = "cull_compute_pipeline";
        CullPipeline = Device.createComputePipeline(Desc);
        if (!CullPipeline) {
            LOG_ERROR(LogSceneGraph, "cull compute 管线创建失败");
        }
        return CullPipeline;
    }

    /** @brief cluster compute 管线(cluster.comp; set0 帧+灯光 UBO + set1 SSBO)。 */
    std::shared_ptr<rhi::RPipeline> ensureClusterPipeline()
    {
        if (ClusterPipeline) {
            return ClusterPipeline;
        }
        if (!ensureClusterLayouts()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Cs = Backend->shaders().get(Device, shaders::ClusterShader, rhi::EShaderStage_t::Compute);
        if (!Cs) {
            LOG_ERROR(LogSceneGraph, "cluster 着色器缺失, 管线创建中止");
            return nullptr;
        }

        rhi::ComputePipelineDescriptor Desc;
        Desc.Layout = ClusterPipelineLayout;
        Desc.Compute = {Cs, {}};
        Desc.DebugName = "cluster_compute_pipeline";
        ClusterPipeline = Device.createComputePipeline(Desc);
        if (!ClusterPipeline) {
            LOG_ERROR(LogSceneGraph, "cluster compute 管线创建失败");
        }
        return ClusterPipeline;
    }

    /** @brief 阴影深度前级管线: 无颜色, D16; Back cull + depth bias(动态)。 */
    std::shared_ptr<rhi::RPipeline> ensureShadowPipeline()
    {
        if (ShadowPipeline) {
            return ShadowPipeline;
        }
        if (!ensureShadowLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::SceneDepthShader, rhi::EShaderStage_t::Vertex);
        if (!Vs) {
            LOG_ERROR(LogSceneGraph, "scene_depth 着色器缺失, 阴影管线创建中止");
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = ShadowPipelineLayout;   // set0 仅 binding1(灯光 UBO)+ push(80B)
        Desc.Rendering.ColorAttachmentCount = 0;
        Desc.Rendering.DepthFormat = rhi::EFormat::D16_UNorm;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};
        // 深度前级只消费位置(location 0): 若沿用全属性布局, 校验层会报
        // "attribute not consumed" VUID 警告; 其余属性对深度无贡献。
        Desc.VertexInput.Buffers = {rhi::VertexBufferLayout{0, SceneVertexStride, rhi::EVertexInputRate::PerVertex}};
        Desc.VertexInput.Attributes = {
            rhi::VertexAttribute{0, 0, 0, rhi::EVertexFormat::Float3},
        };
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::TriangleList;
        // 绕序补偿: 场景相机路径两次 Y 翻转(投影翻转 × 视口下向)净不变,
        // 阴影正交路径只有视口一次翻转 → 世界 CCW 三角形在帧缓冲呈 CW,
        // 被 Back 剔除(表现为地面等正面缺失)。FrontFace 取 Clockwise 补偿
        // (B1 曾残留一行 CounterClockwise 覆盖使补偿失效 —— 地面等正面被
        // 整体剔除、阴影图只剩背向面, 已移除)。
        Desc.Rasterizer.Cull = rhi::ECullMode::Back;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::Clockwise;
        // 深度偏置为静态管线状态(Constant=1.25, Slope=1.0), 缓解阴影痤疮。
        Desc.Rasterizer.DepthBiasEnable = true;
        Desc.Rasterizer.DepthBiasConstant = ShadowDepthBiasConstant;
        Desc.Rasterizer.DepthBiasClamp = 0.0f;
        Desc.Rasterizer.DepthBiasSlope = ShadowDepthBiasSlope;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = "scene_depth_pipeline";
        ShadowPipeline = Device.createGraphicsPipeline(Desc);
        if (!ShadowPipeline) {
            LOG_ERROR(LogSceneGraph, "scene_depth 管线创建失败");
        }
        return ShadowPipeline;
    }

    /** @brief 全屏后处理管线基座(fullscreen.vert + 给定片元, RGBA16F)。 */
    std::shared_ptr<rhi::RPipeline> createFullscreenPipeline(std::string_view FragName,
                                                             rhi::EFormat ColorFormat,
                                                             std::string_view DebugName)
    {
        if (!ensureBloomLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, FragName, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, FragName, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            LOG_ERROR(LogSceneGraph, "{} 着色器缺失, 管线创建中止", FragName);
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = BloomPipelineLayout;
        Desc.Rendering.ColorFormats[0] = ColorFormat;
        Desc.Rendering.ColorAttachmentCount = 1;
        Desc.Rendering.DepthFormat = rhi::EFormat::Undefined;   // 无深度
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};
        Desc.Pixel = {Ps, {}};
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::TriangleList;
        Desc.Rasterizer.Cull = rhi::ECullMode::None;   // 全屏三角形(无顶点缓冲, SV_VertexID)
        Desc.DebugName = std::string(DebugName);
        auto Pipeline = Device.createGraphicsPipeline(Desc);
        if (!Pipeline) {
            LOG_ERROR(LogSceneGraph, "{} 管线创建失败", DebugName);
        }
        return Pipeline;
    }

    std::shared_ptr<rhi::RPipeline> ensureBloomBrightPipeline()
    {
        if (!BloomBrightPipeline) {
            BloomBrightPipeline = createFullscreenPipeline(shaders::BloomBrightShader,
                                                           rhi::EFormat::RGBA16_Float,
                                                           "bloom_bright_pipeline");
        }
        return BloomBrightPipeline;
    }

    std::shared_ptr<rhi::RPipeline> ensureBloomBlurPipeline()
    {
        if (!BloomBlurPipeline) {
            BloomBlurPipeline = createFullscreenPipeline(shaders::BloomBlurShader,
                                                         rhi::EFormat::RGBA16_Float,
                                                         "bloom_blur_pipeline");
        }
        return BloomBlurPipeline;
    }

    std::shared_ptr<rhi::RPipeline> ensureCompositePipeline(rhi::EFormat Format)
    {
        uint32_t const Key = static_cast<uint32_t>(Format);
        auto It = CompositePipelineCache.find(Key);
        if (It != CompositePipelineCache.end()) {
            return It->second;
        }
        auto Pipeline = createFullscreenPipeline(shaders::BloomCompositeShader, Format,
                                                 "bloom_composite_pipeline");
        if (Pipeline) {
            CompositePipelineCache.emplace(Key, Pipeline);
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
        if (S.FrameBuffer && S.LightsBuffer) {
            return S;
        }
        rhi::RDevice& Device = Backend->device();
        if (!S.FrameBuffer) {
            rhi::BufferDescriptor Desc;
            Desc.Size = FrameUboBytes;
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_frame_ubo";
            S.FrameBuffer = Device.createBuffer(Desc);
            if (S.FrameBuffer) {
                S.FrameMapped = static_cast<uint8_t*>(S.FrameBuffer->map(0, FrameUboBytes));
            } else {
                LOG_ERROR(LogSceneGraph, "帧 UBO(256B)创建失败(槽位 {})", Slot);
            }
        }
        if (!S.LightsBuffer) {
            rhi::BufferDescriptor Desc;
            Desc.Size = LightsUboBytes;
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_lights_ubo";
            S.LightsBuffer = Device.createBuffer(Desc);
            if (S.LightsBuffer) {
                S.LightsMapped = static_cast<uint8_t*>(S.LightsBuffer->map(0, LightsUboBytes));
            } else {
                LOG_ERROR(LogSceneGraph, "灯光 UBO(7184B)创建失败(槽位 {})", Slot);
            }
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

    /** @brief 实例 SSBO(Storage, CPUToGPU 持久映射; 容量倍增, 同调试 VB)。 */
    InstanceSsbSlot& ensureInstanceSsb(uint32_t Slot, uint64_t Bytes)
    {
        if (Slot >= InstanceSsbRing.size()) {
            InstanceSsbRing.resize(Slot + 1);
        }
        InstanceSsbSlot& S = InstanceSsbRing[Slot];
        if (S.Buffer && S.Capacity >= Bytes && S.Mapped) {
            return S;
        }
        uint64_t const NewCapacity = std::max<uint64_t>(S.Capacity * 2, Bytes);
        rhi::BufferDescriptor Desc;
        Desc.Size = NewCapacity;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage);
        Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName = "scene_instance_ssbo";
        auto NewBuffer = Backend->device().createBuffer(Desc);
        if (!NewBuffer) {
            LOG_ERROR(LogSceneGraph, "实例 SSBO 创建失败(槽位 {})", Slot);
            return S;
        }
        uint8_t* NewMapped = static_cast<uint8_t*>(NewBuffer->map(0, NewCapacity));
        if (!NewMapped) {
            LOG_ERROR(LogSceneGraph, "实例 SSBO map 失败(槽位 {})", Slot);
            return S;
        }
        S.Buffer = std::move(NewBuffer);
        S.Mapped = NewMapped;
        S.Capacity = NewCapacity;
        return S;
    }

    /** @brief cull count 读回缓冲(4B, GPUToCPU + TransferDst; 每帧槽位一份)。 */
    CountReadbackSlot& ensureCountReadback(uint32_t Slot)
    {
        if (Slot >= CountReadbackRing.size()) {
            CountReadbackRing.resize(Slot + 1);
        }
        CountReadbackSlot& S = CountReadbackRing[Slot];
        if (S.Buffer && S.Mapped) {
            return S;
        }
        rhi::BufferDescriptor Desc;
        Desc.Size = CullCountBytes;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferDst);
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUToCPU;
        Desc.PersistentlyMapped = true;
        Desc.DebugName = "cull_count_readback";
        S.Buffer = Backend->device().createBuffer(Desc);
        if (!S.Buffer) {
            LOG_ERROR(LogSceneGraph, "cull count 读回缓冲创建失败(槽位 {})", Slot);
            return S;
        }
        S.Mapped = static_cast<uint8_t*>(S.Buffer->map(0, CullCountBytes));
        if (!S.Mapped) {
            LOG_ERROR(LogSceneGraph, "cull count 读回缓冲 map 失败(槽位 {})", Slot);
        }
        return S;
    }

    /** @brief 场景 set0 绑定组(键 = ShadowView.get(); 键变化才重建)。 */
    std::shared_ptr<rhi::RBindGroup> ensureFrameBindGroup(FrameUboSlot& S, rdg::PassContext& Ctx)
    {
        if (!ensureSharedLayout() || !S.FrameBuffer || !S.LightsBuffer) {
            return nullptr;
        }
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RImageView> ShadowView;
        if (B.ShadowEnabled) {
            if (!ensureShadowCompareSampler()) {
                return nullptr;
            }
            ShadowView = Ctx.view(B.ShadowMap);   // RDG 瞬态视图(执行期解析)
            if (!ShadowView) {
                return nullptr;
            }
        } else {
            if (!ensureShadowWhite()) {
                return nullptr;
            }
            ShadowView = ShadowWhiteView;
        }
        uintptr_t const Key = reinterpret_cast<uintptr_t>(ShadowView.get());
        if (S.BindGroup && S.BindGroupShadowViewKey == Key) {
            return S.BindGroup;   // 命中: 同帧同槽位复用(每帧至多重建一次/槽位)
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = Set0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{S.FrameBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            1, 0, rhi::BufferBinding{S.LightsBuffer, 0, LightsUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            2, 0, rhi::CombinedImageSamplerBinding{ShadowView, ShadowCompareSampler}});
        Desc.DebugName = "scene_frame_bindgroup";
        S.BindGroup = Backend->device().createBindGroup(Desc);
        if (!S.BindGroup) {
            LOG_ERROR(LogSceneGraph, "帧 bind group 创建失败");
        } else {
            S.BindGroupShadowViewKey = Key;
        }
        return S.BindGroup;
    }

    /** @brief 阴影 pass set0 绑定组(仅 binding1 = 灯光 UBO; 每槽位缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureShadowBindGroup(FrameUboSlot& S)
    {
        if (!ensureShadowLayout() || !S.LightsBuffer) {
            return nullptr;
        }
        if (S.ShadowBindGroup) {
            return S.ShadowBindGroup;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = ShadowSet0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            1, 0, rhi::BufferBinding{S.LightsBuffer, 0, LightsUboBytes}});
        Desc.DebugName = "scene_shadow_bindgroup";
        S.ShadowBindGroup = Backend->device().createBindGroup(Desc);
        if (!S.ShadowBindGroup) {
            LOG_ERROR(LogSceneGraph, "阴影 bind group 创建失败");
        }
        return S.ShadowBindGroup;
    }

    /** @brief cull compute set0(binding0 = 帧 UBO; 每槽位缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureCullSet0Group(FrameUboSlot& S)
    {
        if (!ensureCullLayouts() || !S.FrameBuffer) {
            return nullptr;
        }
        if (S.CullSet0Group) {
            return S.CullSet0Group;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = CullSet0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{S.FrameBuffer, 0, FrameUboBytes}});
        Desc.DebugName = "cull_set0_bindgroup";
        S.CullSet0Group = Backend->device().createBindGroup(Desc);
        if (!S.CullSet0Group) {
            LOG_ERROR(LogSceneGraph, "cull set0 bind group 创建失败");
        }
        return S.CullSet0Group;
    }

    /** @brief cluster compute set0(binding0/1 = 帧+灯光 UBO; 每槽位缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureClusterSet0Group(FrameUboSlot& S)
    {
        if (!ensureClusterLayouts() || !S.FrameBuffer || !S.LightsBuffer) {
            return nullptr;
        }
        if (S.ClusterSet0Group) {
            return S.ClusterSet0Group;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = ClusterSet0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{S.FrameBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            1, 0, rhi::BufferBinding{S.LightsBuffer, 0, LightsUboBytes}});
        Desc.DebugName = "cluster_set0_bindgroup";
        S.ClusterSet0Group = Backend->device().createBindGroup(Desc);
        if (!S.ClusterSet0Group) {
            LOG_ERROR(LogSceneGraph, "cluster set0 bind group 创建失败");
        }
        return S.ClusterSet0Group;
    }

    // ---- set1 绑定组指针键哈希(跨帧缓存键; 与 RDG 材质化缓存配套) ----
    [[nodiscard]] static uint64_t hashPointerKey(std::initializer_list<void const*> Ptrs)
    {
        uint64_t H = 14695981039346656037ull;   // FNV-1a offset
        for (void const* P : Ptrs)
        {
            uint64_t const V = reinterpret_cast<uintptr_t>(P);
            H ^= V;
            H *= 1099511628211ull;               // FNV prime
        }
        return H;
    }

    /** @brief cull compute set1(实例/网格常量/args/count; 瞬态缓冲现已跨帧稳定)。 */
    std::shared_ptr<rhi::RBindGroup> ensureCullSet1Group(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!ensureCullLayouts() || B.View.FrameSlot >= InstanceSsbRing.size()) {
            return nullptr;
        }
        InstanceSsbSlot const& Inst = InstanceSsbRing[B.View.FrameSlot];
        std::shared_ptr<rhi::RBuffer> const Args = Ctx.buffer(B.DrawArgs);
        std::shared_ptr<rhi::RBuffer> const Count = Ctx.buffer(B.CountBuffer);
        std::shared_ptr<rhi::RBuffer> const MeshConsts = Backend->meshes().meshConstantsBuffer();
        if (!Inst.Buffer || !Args || !Count || !MeshConsts) {
            return nullptr;
        }
        uint64_t const Key = hashPointerKey({Inst.Buffer.get(), MeshConsts.get(),
                                             Args.get(), Count.get()});
        if (auto It = CullSet1Groups.find(Key); It != CullSet1Groups.end()) {
            return It->second;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = CullSet1Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{Inst.Buffer, 0, 0}});       // 实例 SSBO(RO)
        Desc.Entries.push_back(rhi::BindGroupEntry{
            1, 0, rhi::BufferBinding{MeshConsts, 0, 0}});         // per-mesh 常量(RO)
        Desc.Entries.push_back(rhi::BindGroupEntry{
            2, 0, rhi::BufferBinding{Args, 0, 0}});              // DrawArgs(RW)
        Desc.Entries.push_back(rhi::BindGroupEntry{
            3, 0, rhi::BufferBinding{Count, 0, 0}});             // CountBuffer(RW)
        Desc.DebugName = "cull_set1_bindgroup";
        auto Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            LOG_ERROR(LogSceneGraph, "cull set1 bind group 创建失败");
            return nullptr;
        }
        CullSet1Groups.emplace(Key, Group);
        return Group;
    }

    /** @brief cluster compute set1(ClusterOffsets/LightIndexList; 跨帧缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureClusterSet1Group(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!ensureClusterLayouts()) {
            return nullptr;
        }
        std::shared_ptr<rhi::RBuffer> const Offsets = Ctx.buffer(B.ClusterOffsets);
        std::shared_ptr<rhi::RBuffer> const List = Ctx.buffer(B.LightIndexList);
        if (!Offsets || !List) {
            return nullptr;
        }
        uint64_t const Key = hashPointerKey({Offsets.get(), List.get()});
        if (auto It = ClusterSet1Groups.find(Key); It != ClusterSet1Groups.end()) {
            return It->second;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = ClusterSet1Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            4, 0, rhi::BufferBinding{Offsets, 0, 0}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            5, 0, rhi::BufferBinding{List, 0, 0}});
        Desc.DebugName = "cluster_set1_bindgroup";
        auto Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            LOG_ERROR(LogSceneGraph, "cluster set1 bind group 创建失败");
            return nullptr;
        }
        ClusterSet1Groups.emplace(Key, Group);
        return Group;
    }

    /** @brief 几何 set1(实例 SSBO + cluster 缓冲; 跨帧缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureGeometrySet1Group(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!ensureSceneSet1Layout() || B.View.FrameSlot >= InstanceSsbRing.size()) {
            return nullptr;
        }
        InstanceSsbSlot const& Inst = InstanceSsbRing[B.View.FrameSlot];
        std::shared_ptr<rhi::RBuffer> const Offsets = Ctx.buffer(B.ClusterOffsets);
        std::shared_ptr<rhi::RBuffer> const List = Ctx.buffer(B.LightIndexList);
        if (!Inst.Buffer || !Offsets || !List) {
            return nullptr;
        }
        uint64_t const Key = hashPointerKey({Inst.Buffer.get(), Offsets.get(), List.get()});
        if (auto It = GeometrySet1Groups.find(Key); It != GeometrySet1Groups.end()) {
            return It->second;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = SceneSet1Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::BufferBinding{Inst.Buffer, 0, 0}});       // 实例 SSBO(RO, VS)
        Desc.Entries.push_back(rhi::BindGroupEntry{
            4, 0, rhi::BufferBinding{Offsets, 0, 0}});           // cluster 计数(RO, PS)
        Desc.Entries.push_back(rhi::BindGroupEntry{
            5, 0, rhi::BufferBinding{List, 0, 0}});              // 光索引列表(RO, PS)
        Desc.DebugName = "scene_geometry_set1_bindgroup";
        auto Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            LOG_ERROR(LogSceneGraph, "几何 set1 bind group 创建失败");
            return nullptr;
        }
        GeometrySet1Groups.emplace(Key, Group);
        return Group;
    }

    // ========================================================================
    // 阴影白图(设备级 1×1 D16, 值 1.0; 一次性上传)
    // ========================================================================

    /** @brief 阴影深度比较采样器(LessEqual + ClampToBorder 白; 两条阴影路径共用)。 */
    bool ensureShadowCompareSampler()
    {
        if (ShadowCompareSampler) {
            return true;
        }
        rhi::SamplerDescriptor Desc;
        Desc.MinFilter = rhi::EFilterMode::Nearest;
        Desc.MagFilter = rhi::EFilterMode::Nearest;
        Desc.MipFilter = rhi::EFilterMode::Nearest;
        Desc.AddressU = rhi::ESamplerAddressMode::ClampToBorder;
        Desc.AddressV = rhi::ESamplerAddressMode::ClampToBorder;
        Desc.AddressW = rhi::ESamplerAddressMode::ClampToBorder;
        // border white 使 UV 出界的比较恒成功 → 不阴影(与 HLSL 侧判定双保险)。
        Desc.BorderColor = rhi::EBorderColor::FloatOpaqueWhite;
        Desc.MipLodBias = 0.0f;
        Desc.MinLod = 0.0f;
        Desc.MaxLod = 1.0f;
        Desc.MaxAnisotropy = 1.0f;
        Desc.CompareEnable = true;
        Desc.CompareOp = rhi::ECompareOp::LessEqual;
        Desc.DebugName = "scene_shadow_compare_sampler";
        ShadowCompareSampler = Backend->device().createSampler(Desc);
        if (!ShadowCompareSampler) {
            LOG_ERROR(LogSceneGraph, "阴影比较采样器创建失败");
            return false;
        }
        return true;
    }

    bool ensureShadowWhite()
    {
        if (ShadowWhiteView && ShadowCompareSampler) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        if (!ensureShadowCompareSampler()) {
            return false;
        }
        if (!ShadowWhiteView) {
            rhi::ImageDescriptor Desc;
            Desc.Format = rhi::EFormat::D16_UNorm;
            Desc.Dimension = rhi::EImageDimension::Texture2D;
            Desc.Width = 1;
            Desc.Height = 1;
            Desc.Depth = 1;
            Desc.MipLevels = 1;
            Desc.ArrayLayers = 1;
            Desc.Samples = rhi::ESampleCount::Count1;
            Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled) | rhi::EImageUsage_t::TransferDst;
            Desc.SharingMode = rhi::ESharingMode::Exclusive;
            Desc.Tiling = rhi::EImageTiling::Optimal;
            Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
            Desc.DebugName = "scene_shadow_white";
            ShadowWhiteImage = Device.createImage(Desc);
            if (!ShadowWhiteImage) {
                LOG_ERROR(LogSceneGraph, "阴影白图创建失败");
                return false;
            }
            ShadowWhiteView = Device.createImageView(rhi::ImageViewDescriptor{
                ShadowWhiteImage, rhi::EFormat::D16_UNorm, rhi::EImageDimension::Texture2D,
                rhi::EImageAspect::Depth, 0, 1, 0, 1});
            if (!ShadowWhiteView) {
                LOG_ERROR(LogSceneGraph, "阴影白图视图创建失败");
                return false;
            }
        }
        // 上传 1.0(D16 UNorm = 0xFFFF)改为帧内录制(评审 2026-12-23): 备好
        // 2 字节持久 staging 并挂起上传, WhiteUploadPass 在本帧命令流录制
        // barrier+copy, 随 RhiThread 帧提交执行 —— 不再直提提交(与 RhiThread
        // 帧提交并发使用同一 VkQueue 触发校验层 THREADING ERROR).
        if (!ShadowWhiteStaging) {
            rhi::BufferDescriptor StagingDesc;
            StagingDesc.Size = 2;
            StagingDesc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
            StagingDesc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            StagingDesc.PersistentlyMapped = true;
            StagingDesc.DebugName = "scene_shadow_white_staging";
            ShadowWhiteStaging = Device.createBuffer(StagingDesc);
            if (!ShadowWhiteStaging) {
                LOG_ERROR(LogSceneGraph, "阴影白图 staging 创建失败");
                return false;
            }
            void* Mapped = ShadowWhiteStaging->map(0, 2);
            if (!Mapped) {
                LOG_ERROR(LogSceneGraph, "阴影白图 staging 映射失败");
                return false;
            }
            static_cast<uint8_t*>(Mapped)[0] = 0xFF;
            static_cast<uint8_t*>(Mapped)[1] = 0xFF;
            ShadowWhiteStaging->unmap();
            WhiteUploadPending = true;
        }
        return true;
    }

    // ---- 白图帧内上传 pass(声明期在 Passes 首位; 仅在挂起时存在) ----
    void declareWhiteUpload(ScenePassDeclare& D)
    {
        if (!WhiteUploadPending) {
            return;
        }
        // 无资源访问的副作用 pass(设备级上传): 经 RDG 裁剪豁免保留(见
        // rdg/RDG.cpp cullPasses 的无访问 pass 规则).
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addCopyPass(
            "shadow_white_upload", [this](rdg::PassContext& Ctx) { recordWhiteUpload(Ctx); });
    }

    void recordWhiteUpload(rdg::PassContext& Ctx)
    {
        if (!WhiteUploadPending || !ShadowWhiteStaging || !ShadowWhiteImage) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        rhi::ImageBarrier ToCopyDst{
            ShadowWhiteImage,
            rhi::EResourceState::Undefined,
            rhi::EResourceState::CopyDst,
            {rhi::EImageAspect::Depth, 0, 1, 0, 1},
            std::nullopt,
            std::nullopt,
        };
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopyDst, 1));
        rhi::BufferImageCopyRegion Region;
        Region.BufferOffset = 0;
        Region.BufferRowLength = 0;
        Region.BufferImageHeight = 0;
        Region.Image = {rhi::EImageAspect::Depth, 0, 1, 0, 1};
        Region.ImageOffset = {0, 0, 0};
        Region.ImageExtent = {1, 1, 1};
        CommandList.copyBufferToImage(ShadowWhiteStaging, ShadowWhiteImage,
                                      std::span<rhi::BufferImageCopyRegion const>(&Region, 1));
        rhi::ImageBarrier ToRead{
            ShadowWhiteImage,
            rhi::EResourceState::CopyDst,
            rhi::EResourceState::ShaderReadOnly,
            {rhi::EImageAspect::Depth, 0, 1, 0, 1},
            std::nullopt,
            std::nullopt,
        };
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
        WhiteUploadPending = false;   // 录制完毕(随本帧提交统一执行)
    }

    // ========================================================================
    // Bloom 绑定组(执行期视图; 每帧缓存, build 清零)
    // ========================================================================

    std::shared_ptr<rhi::RBindGroup> ensureBloomBindGroup(std::shared_ptr<rhi::RImageView> const& V0,
                                                          std::shared_ptr<rhi::RImageView> const& V1)
    {
        if (!ensureBloomLayout() || !V0 || !ensureBloomLinearSampler()) {
            return nullptr;
        }
        uintptr_t const K0 = reinterpret_cast<uintptr_t>(V0.get());
        uintptr_t const K1 = V1 ? reinterpret_cast<uintptr_t>(V1.get()) : K0;
        for (auto const& [Key, Group] : BloomBindGroups) {
            if (Key.first == K0 && Key.second == K1) {
                return Group;
            }
        }
        std::shared_ptr<rhi::RImageView> const Second = V1 ? V1 : V0;
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = BloomSet0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            0, 0, rhi::CombinedImageSamplerBinding{V0, BloomLinearSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            1, 0, rhi::CombinedImageSamplerBinding{Second, BloomLinearSampler}});
        Desc.DebugName = "bloom_bindgroup";
        auto Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            LOG_ERROR(LogSceneGraph, "Bloom bind group 创建失败");
            return nullptr;
        }
        BloomBindGroups.emplace_back(std::make_pair(K0, K1), Group);
        return Group;
    }

    // ========================================================================
    // 帧 UBO 内容
    // ========================================================================

    void writePerFrameUniforms(FrameView const& View, scene::RenderScene const& Scene, uint8_t* Dst)
    {
        ScenePerFrameUniforms U{};
        float const Aspect = View.Height > 0
                                 ? static_cast<float>(View.Width) / static_cast<float>(View.Height)
                                 : 1.0f;
        infra::Mat4f const ViewProj = Scene.camera().viewProj(Aspect);
        storeMat4ColumnMajor(ViewProj, U.ViewProj);
        storeMat4ColumnMajor(ViewProj.inverse(), U.InvViewProj);

        U.CameraPos = {Scene.camera().Position.x(), Scene.camera().Position.y(),
                       Scene.camera().Position.z(), 1.0f};
        U.ViewParams = {Scene.camera().Near, Scene.camera().Far,
                        static_cast<float>(View.Width), static_cast<float>(View.Height)};
        // 评审修复: time 原恒 0(与布局契约注释不符)。当前帧级上下文无
        // DeltaSeconds 通道, 以帧号作单调时间代理; 接入真实时钟后再替换。
        U.FrameParams = {static_cast<float>(View.FrameIndex),
                         static_cast<float>(View.FrameIndex),
                         Build.ShadowEnabled ? 1.0f : 0.0f,
                         static_cast<float>(Build.ShadowMapSize)};   // w = 阴影图分辨率(PCF 步进)
        U.Ambient = {0.15f, 0.15f, 0.18f, 0.0f};

        // ---- W6: 后处理数值级参数(每帧快照 → 帧 UBO PostProcess 段) ----
        // 开关级(Settings.Post)变化经 setSettings/bump 使版本失效并重编 RDG;
        // 数值级(Settings.PostProcess)只改帧 UBO 内容 —— 同一 256B 缓冲,
        // 不参与构图哈希, 变化不触发重编(M3 着色器消费该段)。
        U.PostProcess[0] = Settings.PostProcess.BloomThreshold;
        U.PostProcess[1] = Settings.PostProcess.Exposure;
        U.PostProcess[2] = Settings.PostProcess.ToneMapParams;
        U.PostProcess[3] = Settings.PostProcess.SsaoParams;

        std::memcpy(Dst, &U, sizeof(U));
    }

    void writeLightsUniforms(scene::RenderScene const& Scene, uint8_t* Dst)
    {
        SceneLightsUniforms U{};
        uint32_t Count = 0;
        uint32_t ShadowLightIndex = ~0u;
        // 阴影预算(B2): 前 min(MaxShadowedLights, 1) 盏 CastShadow 方向光获得
        // ShadowViewProj 与 ShadowLightIndex(v1 仍单阴影图; 多图/多级联留
        // 扩展点)。授予序与 build() 的启用判定一致(按灯光数组顺序)。
        uint32_t const ShadowBudget = std::min(Settings.MaxShadowedLights, 1u);
        uint32_t ShadowGranted = 0;
        for (scene::LightComponent const& L : Scene.lights()) {
            if (Count >= MaxSceneLights) {
                break;   // 超出容量截断
            }
            SceneLightEntry& E = U.Lights[Count];
            E.ColorIntensity = {L.Color.r() * L.Intensity,
                                L.Color.g() * L.Intensity,
                                L.Color.b() * L.Intensity, L.Range};
            if (L.Type == scene::ELightType::Directional) {
                infra::Vec3f const Dir = L.Direction.normalized(infra::Vec3f{0.3f, 1.0f, 0.2f});
                E.DirOrPos = {Dir.x(), Dir.y(), Dir.z(), 0.0f};
            } else {
                E.DirOrPos = {L.Position.x(), L.Position.y(), L.Position.z(), 1.0f};
            }
            E.ConeParams = {L.InnerCone, L.OuterCone, L.SourceRadius, L.Shadow.Bias};
            if (L.CastShadow && L.Type == scene::ELightType::Directional
                && ShadowGranted < ShadowBudget) {
                ShadowLightIndex = Count;                        // 与 build 的启用判定同序一致
                // 完整列主序 16 分量(ortho×view 最后一列是平移量, 不可省略)。
                E.ShadowViewProj = Build.LightViewProj;
                ++ShadowGranted;
            }
            ++Count;
        }
        U.Count = Count;
        U.ShadowLightIndex = ShadowLightIndex;
        std::memcpy(Dst, &U, sizeof(U));
    }

    // ========================================================================
    // 阴影光 VP: 相机视锥 8 角点 → 光空间 AABB → 正交包围(±50m 深容差)
    // ========================================================================

    [[nodiscard]] infra::Mat4f computeLightViewProj(scene::RenderScene const& Scene,
                                                    infra::Vec3f const& LightDir)
    {
        // 阴影正交包围(1 级联)按【场景世界 AABB】收紧 —— 不用相机视锥:
        // 视锥深达 Far(默认 1000m), 其光空间 AABB 可达公里级, 阴影图分辨率
        // 被稀释到每纹素数米, 小物体阴影只剩 1 纹素且被 PCF 抹成伪影带。
        // 采样只发生在可见几何上, 场景 AABB 内的几何必在包围内, 收紧无损。
        std::optional<infra::AABB> SceneBounds;
        for (scene::MeshComponent const& Mesh : Scene.meshes()) {
            scene::GpuMesh const* Gpu = Backend->meshes().get(Mesh.Mesh);
            if (!Gpu) {
                continue;   // 未注册网格无包围信息
            }
            infra::AABB const Transformed = Gpu->Bounds.transformed(Mesh.LocalToWorld.toMatrix());
            SceneBounds = SceneBounds ? SceneBounds->united(Transformed) : Transformed;
        }
        if (!SceneBounds) {
            // 无网格场景: 回退相机视锥 AABB(近平面附近区域)。
            SceneBounds = infra::AABB{infra::Vec3f{-1.0f}, infra::Vec3f{1.0f}};
            SceneBounds = SceneBounds->transformed(Scene.camera().viewProj(1.0f).inverse());
        }

        infra::Vec3f const Min = SceneBounds->Min;
        infra::Vec3f const Max = SceneBounds->Max;
        infra::Vec3f const Center = SceneBounds->center();
        float const Radius = SceneBounds->extents().length();

        infra::Vec3f const Dir = LightDir.normalized(infra::Vec3f{0.3f, 1.0f, 0.2f});
        infra::Vec3f const Up = std::abs(Dir.y()) > 0.99f
                                    ? infra::Vec3f{1.0f, 0.0f, 0.0f}
                                    : infra::Vec3f{0.0f, 1.0f, 0.0f};
        // 光眼放在包围球前 Radius + 50(评审修正注释): 阴影相机的视线方向
        // (Forward)取 -Dir = 逆着光照传播方向观察 —— 即光眼位于"光发出侧"、
        // 朝场景回望, 与光照传播方向(+Dir)相反。这样阴影图记录的是受光面
        // 的最近深度; 若取 +Dir, 背面剔除翻转, 面向光的面被裁掉, 阴影图
        // 只剩背向面(整地面误判为阴影)。
        infra::Vec3f const Eye = Center + Dir * (Radius + 50.0f);
        infra::Mat4f const LightView = infra::Mat4f::lookAt(Eye, Center, Up);

        // 场景 AABB 8 角点 → 光空间 AABB → 正交包围(±5m 深容差)。
        std::array<infra::Vec3f, 8> Corners{};
        for (uint32_t I = 0; I < 8; ++I) {
            Corners[I] = {
                (I & 1) ? Max.x() : Min.x(),
                (I & 2) ? Max.y() : Min.y(),
                (I & 4) ? Max.z() : Min.z(),
            };
        }
        infra::Vec3f LMin = LightView.transformPoint(Corners[0]);
        infra::Vec3f LMax = LMin;
        for (uint32_t I = 1; I < 8; ++I) {
            infra::Vec3f const P = LightView.transformPoint(Corners[I]);
            LMin = {std::min(LMin.x(), P.x()), std::min(LMin.y(), P.y()), std::min(LMin.z(), P.z())};
            LMax = {std::max(LMax.x(), P.x()), std::max(LMax.y(), P.y()), std::max(LMax.z(), P.z())};
        }
        float const Near = -LMax.z() - 5.0f;   // 近端朝光方向扩 5m
        float const Far = -LMin.z() + 5.0f;
        infra::Mat4f const Ortho = infra::Mat4f::ortho(LMin.x(), LMax.x(), LMin.y(), LMax.y(), Near, Far);
        return Ortho * LightView;
    }

    // ========================================================================
    // Pass 声明(declare 期: 资源访问 + add*Pass; 回调只捕获 this=Impl*)
    // ========================================================================

    void declareShadow(ScenePassDeclare& D)
    {
        if (!D.ShadowEnabled || !D.ShadowMap.isValid()) {
            return;
        }
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.ShadowMap;
        Depth.ReadOnly = false;
        Depth.Load = rhi::ELoadOp::Clear;
        Depth.Store = rhi::EStoreOp::Store;   // 几何/调试 Pass 采样消费
        Depth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
        std::array<rdg::RenderTargetDesc, 0> const NoColors{};
        // 深度附件自动声明 write(DepthWrite); 无颜色附件。
        [[maybe_unused]] rdg::PassId const ShadowPassId = D.Graph.addRenderPass(
            "shadow", NoColors, Depth, [this](rdg::PassContext& Ctx) { recordShadow(Ctx); });
    }

    void declareCullClear(ScenePassDeclare& D)
    {
        if (!Build.DrawArgs.isValid() || !Build.CountBuffer.isValid()) {
            return;
        }
        // 帧首清零: 零 args(indexCount=0)的间接绘制为 no-op, 使读回计数陈旧
        // 时越界槽位无害(见文件头 cull_clear 注释)。
        D.Graph.write(Build.DrawArgs, rdg::ERdgState::CopyDst);
        D.Graph.write(Build.CountBuffer, rdg::ERdgState::CopyDst);
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addCopyPass(
            "cull_clear", [this](rdg::PassContext& Ctx) { recordCullClear(Ctx); });
    }

    void declareCull(ScenePassDeclare& D)
    {
        if (!Build.DrawArgs.isValid() || !Build.CountBuffer.isValid()) {
            return;
        }
        D.Graph.write(Build.DrawArgs, rdg::ERdgState::ShaderStorage);
        D.Graph.write(Build.CountBuffer, rdg::ERdgState::ShaderStorage);
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "cull", [this](rdg::PassContext& Ctx) { recordCull(Ctx); });
    }

    void declareCluster(ScenePassDeclare& D)
    {
        if (!Build.ClusterOffsets.isValid() || !Build.LightIndexList.isValid()) {
            return;
        }
        D.Graph.write(Build.ClusterOffsets, rdg::ERdgState::ShaderStorage);
        D.Graph.write(Build.LightIndexList, rdg::ERdgState::ShaderStorage);
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "cluster", [this](rdg::PassContext& Ctx) { recordCluster(Ctx); });
    }

    void declareCountReadback(ScenePassDeclare& D)
    {
        if (!Build.CountBuffer.isValid()) {
            return;
        }
        // count → 每帧槽位 4B GPUToCPU 读回(帧 N 复制, 槽位复用帧读取)。
        D.Graph.read(Build.CountBuffer, rdg::ERdgState::CopySrc);
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addCopyPass(
            "count_readback", [this](rdg::PassContext& Ctx) { recordCountReadback(Ctx); });
    }

    void declareGeometry(ScenePassDeclare& D)
    {
        if (D.ShadowEnabled && D.ShadowMap.isValid()) {
            // 片元 PCF 采样阴影图: RDG 自动插 DepthWrite→ShaderReadOnly 屏障。
            D.Graph.read(D.ShadowMap, rdg::ERdgState::ShaderReadOnly);
        }
        // B2: 间接参数(cull 产出)与 cluster 缓冲(几何片元消费)。
        if (Build.DrawArgs.isValid()) {
            D.Graph.read(Build.DrawArgs, rdg::ERdgState::IndirectArgument);
        }
        if (Build.ClusterOffsets.isValid()) {
            D.Graph.read(Build.ClusterOffsets, rdg::ERdgState::ShaderReadOnly);
        }
        if (Build.LightIndexList.isValid()) {
            D.Graph.read(Build.LightIndexList, rdg::ERdgState::ShaderReadOnly);
        }
        std::array<rdg::RenderTargetDesc, 1> const Colors{
            rdg::RenderTargetDesc{
                D.SceneColor,
                rhi::ELoadOp::Clear,
                rhi::EStoreOp::Store,
                rhi::ClearColorValue{D.View.ClearColor.R, D.View.ClearColor.G,
                                     D.View.ClearColor.B, 1.0f},   // 清屏色 = View.ClearColor(alpha=1)
            },
        };
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.Depth;
        Depth.ReadOnly = false;
        Depth.Load = rhi::ELoadOp::Clear;
        bool const HasDebug = Build.DebugLines != nullptr && !Build.DebugLines->lines().empty();
        Depth.Store = HasDebug ? rhi::EStoreOp::Store : rhi::EStoreOp::DontCare;
        Depth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
        [[maybe_unused]] rdg::PassId const GeometryPassId = D.Graph.addRenderPass(
            "geometry", Colors, Depth, [this](rdg::PassContext& Ctx) { recordGeometry(Ctx); });
    }

    void declareDebugLines(ScenePassDeclare& D)
    {
        if (Build.DebugLines == nullptr || Build.DebugLines->lines().empty()) {
            return;
        }
        if (D.ShadowEnabled && D.ShadowMap.isValid()) {
            D.Graph.read(D.ShadowMap, rdg::ERdgState::ShaderReadOnly);   // 同 set0/同片元
        }
        std::array<rdg::RenderTargetDesc, 1> const Colors{
            rdg::RenderTargetDesc{D.SceneColor, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.Depth;
        Depth.ReadOnly = false;
        Depth.Load = rhi::ELoadOp::Load;        // 深度测试需要既有深度
        Depth.Store = rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const DebugPassId = D.Graph.addRenderPass(
            "debug_lines", Colors, Depth, [this](rdg::PassContext& Ctx) { recordDebugLines(Ctx); });
    }

    void declareBloom(ScenePassDeclare& D)
    {
        if (D.BloomEnabled) {
            // bright: SceneColor → BloomA(半分辨率, soft-knee 提取)。
            D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
            std::array<rdg::RenderTargetDesc, 1> const BrightColors{
                rdg::RenderTargetDesc{D.BloomA, rhi::ELoadOp::DontCare, rhi::EStoreOp::Store, std::nullopt},
            };
            [[maybe_unused]] rdg::PassId const BrightPassId = D.Graph.addRenderPass(
                "bloom_bright", BrightColors, std::nullopt,
                [this](rdg::PassContext& Ctx) { recordBloomBright(Ctx); });

            // blur H: BloomA → BloomB。
            D.Graph.read(D.BloomA, rdg::ERdgState::ShaderReadOnly);
            std::array<rdg::RenderTargetDesc, 1> const BlurHColors{
                rdg::RenderTargetDesc{D.BloomB, rhi::ELoadOp::DontCare, rhi::EStoreOp::Store, std::nullopt},
            };
            [[maybe_unused]] rdg::PassId const BlurHPassId = D.Graph.addRenderPass(
                "bloom_blur_h", BlurHColors, std::nullopt,
                [this](rdg::PassContext& Ctx) { recordBloomBlur(Ctx, true); });

            // blur V: BloomB → BloomA(最终结果在 BloomA, composite 读它)。
            D.Graph.read(D.BloomB, rdg::ERdgState::ShaderReadOnly);
            std::array<rdg::RenderTargetDesc, 1> const BlurVColors{
                rdg::RenderTargetDesc{D.BloomA, rhi::ELoadOp::DontCare, rhi::EStoreOp::Store, std::nullopt},
            };
            [[maybe_unused]] rdg::PassId const BlurVPassId = D.Graph.addRenderPass(
                "bloom_blur_v", BlurVColors, std::nullopt,
                [this](rdg::PassContext& Ctx) { recordBloomBlur(Ctx, false); });

            D.Graph.read(D.BloomA, rdg::ERdgState::ShaderReadOnly);
        }
        // composite(恒在): SceneColor + BloomA×Strength → backbuffer。
        D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
        // 评审修复: 交换链图像 acquire 后布局恒为 Undefined, Load=Load 的
        // initialLayout 与 Undefined 不兼容(VUID)且内容本就不保留 ——
        // ClearBackbuffer=false 改走 Load=DontCare(全屏三角形全覆盖, 等价
        // 且合法; 离线路径同)。
        std::array<rdg::RenderTargetDesc, 1> const CompositeColors{
            rdg::RenderTargetDesc{
                D.Backbuffer,
                D.View.ClearBackbuffer ? rhi::ELoadOp::Clear : rhi::ELoadOp::DontCare,
                rhi::EStoreOp::Store,
                D.View.ClearBackbuffer ? std::optional<rhi::ClearColorValue>{D.View.ClearColor}
                                       : std::nullopt,
            },
        };
        [[maybe_unused]] rdg::PassId const CompositePassId = D.Graph.addRenderPass(
            "composite", CompositeColors, std::nullopt,
            [this](rdg::PassContext& Ctx) { recordComposite(Ctx); });
    }

    void declareUI(ScenePassDeclare& D)
    {
        if (!Build.UIPrepared) {
            return;
        }
        std::array<rdg::RenderTargetDesc, 1> const Colors{
            rdg::RenderTargetDesc{D.Backbuffer, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        [[maybe_unused]] rdg::PassId const UIPassId = D.Graph.addRenderPass(
            "ui", Colors, std::nullopt, [this](rdg::PassContext& Ctx) { recordUI(Ctx); });
    }

    // ========================================================================
    // Pass 录制(执行器回调; 屏障已由 RDG 插入)
    // ========================================================================

    void recordShadow(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.ShadowEnabled || !B.Scene) {
            return;
        }
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureShadowPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const BindGroup = ensureShadowBindGroup(Ubo);
        if (!Pipeline || !BindGroup || !Ubo.LightsMapped) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(ShadowPipelineLayout, 0, Groups);

        // 共享 VB/IB 池绑定一次(全部网格共用, 见 MeshRegistry; B2)。
        std::shared_ptr<rhi::RBuffer> const SharedVb = Backend->meshes().sharedVertexBuffer();
        std::shared_ptr<rhi::RBuffer> const SharedIb = Backend->meshes().sharedIndexBuffer();
        if (!SharedVb) {
            return;
        }
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{SharedVb, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);

        for (scene::MeshComponent const& Mesh : B.Scene->meshes()) {
            if (!Mesh.CastShadow) {
                continue;
            }
            scene::GpuMesh const* Gpu = Backend->meshes().get(Mesh.Mesh);
            if (!Gpu) {
                continue;   // 未注册/未上传的网格跳过
            }

            SceneObjectPush Push{};
            storeMat4ColumnMajor(Mesh.LocalToWorld.toMatrix(), Push.Model);

            CommandList.pushConstants(ShadowPipelineLayout,
                              infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
                              0,
                              std::span<std::byte const>{
                                  reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
            if (Gpu->Indexed && SharedIb) {
                CommandList.bindIndexBuffer(SharedIb, 0, rhi::EIndexFormat::UInt32);
                CommandList.drawIndexed(Gpu->IndexCount, 1, Gpu->IndexOffset,
                                        static_cast<int32_t>(Gpu->VertexOffset), 0);
            } else {
                CommandList.draw(Gpu->VertexCount, 1, Gpu->VertexOffset, 0);
            }
        }
    }

    void recordCullClear(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RBuffer> const Args = Ctx.buffer(B.DrawArgs);
        std::shared_ptr<rhi::RBuffer> const Count = Ctx.buffer(B.CountBuffer);
        if (!Args || !Count) {
            Build.CullClearFailed = true;   // 资源缺失 → 视同清零失败(跳过 indirect)
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        uint64_t const ArgsBytes = std::max<uint64_t>(1, B.InstanceCount) * SceneDrawArgsStride;
        bool const ArgsOk = CommandList.fillBuffer(Args, 0, ArgsBytes, 0);
        bool const CountOk = CommandList.fillBuffer(Count, 0, CullCountBytes, 0);
        // 评审修复: 失败时本帧强制跳过 indirect(陈旧 args 会绘出垃圾几何),
        // 不再仅告警一次了事。
        Build.CullClearFailed = !(ArgsOk && CountOk);
        if (Build.CullClearFailed && !FillBufferFailedLogged) {
            FillBufferFailedLogged = true;
            LOG_ERROR(LogSceneGraph, "fillBuffer 不可用(Vulkan 后端应恒支持), cull 清零失败; 本帧跳过 indirect");
        }
    }

    void recordCull(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureCullPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureCullSet0Group(Ubo);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureCullSet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1) {
            return;
        }

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(CullPipelineLayout, 0, Groups);
        CullComputePush const Push{B.InstanceCount, 0, 0, 0};
        CommandList.pushConstants(CullPipelineLayout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                          0,
                          std::span<std::byte const>{
                              reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
        // instanceCount=0 → 0 组(合法 no-op)。
        CommandList.dispatch((B.InstanceCount + CullThreadGroupSize - 1) / CullThreadGroupSize, 1, 1);
    }

    void recordCluster(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureClusterPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureClusterSet0Group(Ubo);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureClusterSet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1) {
            return;
        }

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(ClusterPipelineLayout, 0, Groups);
        CommandList.dispatch((B.ClusterCount + CullThreadGroupSize - 1) / CullThreadGroupSize, 1, 1);
    }

    void recordCountReadback(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (B.View.FrameSlot >= CountReadbackRing.size()) {
            return;
        }
        CountReadbackSlot const& Readback = CountReadbackRing[B.View.FrameSlot];
        std::shared_ptr<rhi::RBuffer> const Count = Ctx.buffer(B.CountBuffer);
        if (!Readback.Buffer || !Count) {
            return;
        }
        rhi::BufferCopyRegion const Region{0, 0, CullCountBytes};
        Ctx.CommandList.copyBuffer(Count, Readback.Buffer,
                                   std::span<rhi::BufferCopyRegion const>(&Region, 1));
    }

    void recordGeometry(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.Scene) {
            return;
        }
        FrameView const& View = B.View;

        FrameUboSlot& Ubo = ensureFrameUbo(View.FrameSlot);
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureScenePipeline();
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureFrameBindGroup(Ubo, Ctx);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureGeometrySet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1 || !Ubo.FrameMapped || !Ubo.LightsMapped) {
            return;
        }
        // 帧/灯光 UBO 内容已在 build 期写入(阴影 pass 先于本 pass 执行, 见 build)。

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);

        // 共享 VB/IB 池绑定一次(全部网格共用; 非索引网格同池不同偏移)。
        if (!B.SharedVertexBuffer) {
            return;
        }
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{B.SharedVertexBuffer, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);

        // 索引网格: GPU 剔除 indirect。帧 N 用上一帧读回计数(槽位复用帧
        // 读取; 首帧 0 → 跳过几何)。计数超过本帧实际可见数时, 越界槽位为
        // 帧首清零的零 args(indexCount=0 → no-op), 语义安全。
        // 评审修复: 清零失败(CullClearFailed)→ 跳过 indirect, 陈旧 args
        // 不得作为绘制参数。
        std::shared_ptr<rhi::RBuffer> const Args = Ctx.buffer(B.DrawArgs);
        uint32_t const DrawCount = B.CullClearFailed ? 0u : std::min(B.PreviousVisibleCount, B.InstanceCount);
        if (DrawCount > 0 && Args && B.SharedIndexBuffer) {
            CommandList.bindIndexBuffer(B.SharedIndexBuffer, 0, rhi::EIndexFormat::UInt32);
            for (uint32_t I = 0; I < DrawCount; ++I) {
                // RHI drawIndexedIndirect 硬编码 drawCount=1、stride 由绑定的
                // UInt32 索引缓冲导出(20B): 每个可见实例一次调用, 语义与
                // 单次多 draw 相同。
                CommandList.drawIndexedIndirect(Args, static_cast<uint64_t>(I) * SceneDrawArgsStride);
            }
        }

        // 非索引网格: CPU 直绘(firstInstance = 实例 SSBO 槽, VS 经
        // SV_InstanceID 读取 Model/BaseColor)。
        for (BuildContext::CpuInstance const& Inst : B.Instances) {
            if (Inst.Indexed) {
                continue;
            }
            CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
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
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureDebugPipeline();
        std::shared_ptr<rhi::RBindGroup> const BindGroup = ensureFrameBindGroup(Ubo, Ctx);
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

    void recordBloomBright(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureBloomBrightPipeline();
        std::shared_ptr<rhi::RImageView> const SceneView = Ctx.view(B.SceneColor);
        std::shared_ptr<rhi::RBindGroup> const BindGroup = ensureBloomBindGroup(SceneView, nullptr);
        if (!Pipeline || !BindGroup) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(BloomPipelineLayout, 0, Groups);

        struct BrightPush
        {
            float Threshold;
            float Pad0, Pad1, Pad2;
        };
        BrightPush const Push{Settings.Post.BloomThreshold, 0.0f, 0.0f, 0.0f};
        CommandList.pushConstants(BloomPipelineLayout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
                          0,
                          std::span<std::byte const>{reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
        CommandList.draw(3, 1, 0, 0);
    }

    void recordBloomBlur(rdg::PassContext& Ctx, bool Horizontal)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureBloomBlurPipeline();
        // H: 读 BloomA 写 BloomB; V: 读 BloomB 写 BloomA。
        std::shared_ptr<rhi::RImageView> const Src = Horizontal ? Ctx.view(B.BloomA) : Ctx.view(B.BloomB);
        std::shared_ptr<rhi::RBindGroup> const BindGroup = ensureBloomBindGroup(Src, nullptr);
        if (!Pipeline || !BindGroup) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(BloomPipelineLayout, 0, Groups);

        struct BlurPush
        {
            float DirX, DirY;
            float TexelX, TexelY;
            float Pad0, Pad1, Pad2, Pad3;   // 32B(与 HLSL BloomBlurPush 对齐)
        };
        float const InvW = Ctx.RenderWidth > 0 ? 1.0f / static_cast<float>(Ctx.RenderWidth) : 1.0f;
        float const InvH = Ctx.RenderHeight > 0 ? 1.0f / static_cast<float>(Ctx.RenderHeight) : 1.0f;
        BlurPush const Push{Horizontal ? 1.0f : 0.0f, Horizontal ? 0.0f : 1.0f, InvW, InvH,
                            0.0f, 0.0f, 0.0f, 0.0f};
        CommandList.pushConstants(BloomPipelineLayout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
                          0,
                          std::span<std::byte const>{reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
        CommandList.draw(3, 1, 0, 0);
    }

    void recordComposite(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureCompositePipeline(B.View.BackbufferFormat);
        std::shared_ptr<rhi::RImageView> const SceneView = Ctx.view(B.SceneColor);
        // Bloom 关闭: binding1 绑场景色自身 + Strength=0 → 直通。
        std::shared_ptr<rhi::RImageView> const BloomView = B.BloomEnabled ? Ctx.view(B.BloomA) : SceneView;
        std::shared_ptr<rhi::RBindGroup> const BindGroup = ensureBloomBindGroup(SceneView, BloomView);
        if (!Pipeline || !BindGroup) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BindGroup};
        CommandList.bindBindGroups(BloomPipelineLayout, 0, Groups);

        struct CompositePush
        {
            float Strength;
            float Pad0, Pad1, Pad2;
        };
        CompositePush const Push{B.BloomEnabled ? Settings.Post.BloomStrength : 0.0f,
                                 0.0f, 0.0f, 0.0f};
        CommandList.pushConstants(BloomPipelineLayout,
                          infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
                          0,
                          std::span<std::byte const>{reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
        CommandList.draw(3, 1, 0, 0);
    }

    void recordUI(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.UIPrepared) {
            return;
        }
        // 合并流已在 build 内经 prepare(span) 上传, record 依次录制全部命令。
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
    Impl->ShadowBudgetLogged = false;   // 设置变化后允许重新提示预算溢出
}

bool SceneRenderGraph::preflightDeviceResources()
{
    // 装配期预置(主线程, 渲染线程启动前): 预创建设备级阴影白图资源
    // (1×1 D16 图像/视图/比较采样器 + 2 字节 staging), 并置 WhiteUploadPending
    // —— 实际上传经 WhiteUploadPass 在首帧命令流中录制, 随 RhiThread 帧提交
    // 执行(评审 2026-12-23: 彻底移除直提提交, 消除与 RhiThread 的 VkQueue
    // 并发使用 THREADING ERROR). build 期 ensureShadowWhite 保留为失败兜底.
    return Impl->ensureShadowWhite();
}

void SceneRenderGraph::build(rdg::RDG& Graph, FrameView const& View,
                             scene::RenderScene const& Scene,
                             scene::DebugDrawList const* DebugLines,
                             ui::UISubmission const* UISubmission)
{
    // 更新每帧构建上下文: 执行回调只经 Impl 读取, RdgPlan 可跨帧缓存复用。
    auto& B = Impl->Build;
    B.View = View;
    B.Scene = &Scene;
    B.DebugLines = DebugLines;
    B.UILists = {};
    B.UIPrepared = false;
    B.ShadowEnabled = false;
    B.BloomEnabled = Impl->Settings.Post.Bloom;
    B.LightViewProj = {};
    B.ShadowLightIndex = ~0u;
    B.ShadowMapSize = std::max(1u, Impl->Settings.ShadowMapSize);
    B.SceneColor = rdg::ResourceId{rdg::InvalidId};
    B.Depth = rdg::ResourceId{rdg::InvalidId};
    B.ShadowMap = rdg::ResourceId{rdg::InvalidId};
    B.BloomA = rdg::ResourceId{rdg::InvalidId};
    B.BloomB = rdg::ResourceId{rdg::InvalidId};
    B.Instances.clear();
    B.InstanceCount = 0;
    B.PreviousVisibleCount = 0;
    B.CullClearFailed = false;
    B.DrawArgs = rdg::ResourceId{rdg::InvalidId};
    B.CountBuffer = rdg::ResourceId{rdg::InvalidId};
    B.ClusterOffsets = rdg::ResourceId{rdg::InvalidId};
    B.LightIndexList = rdg::ResourceId{rdg::InvalidId};
    B.ClusterCount = 0;
    B.TilesX = 0;
    B.TilesY = 0;
    B.SharedVertexBuffer = Impl->Backend->meshes().sharedVertexBuffer();
    B.SharedIndexBuffer = Impl->Backend->meshes().sharedIndexBuffer();
    // Bloom 绑定组按执行期视图缓存: 瞬态视图每帧新建 → 帧首清零(无跨帧增长)。
    Impl->BloomBindGroups.clear();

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
    // 注: 交换链图像 acquire 后内容恒为 Undefined, 跨帧保留(ClearBackbuffer
    // =false)不可表达为 Load=Load(initialLayout=Undefined 时 Load=Load 违
    // VUID)。复合 pass 以 Load=DontCare + 全屏覆盖实现"不需要清屏", 语义
    // 等价且布局合法(见 declareBloom 的复合附件 LoadOp 选择)。
    rdg::ResourceId const Backbuffer = Graph.createTexture(BackbufferDesc);

    // ---- 场景色(HDR 瞬态, 几何/调试 → Bloom → composite 的中间载体) ----
    rdg::TextureDesc SceneColorDesc;
    SceneColorDesc.Format = rhi::EFormat::RGBA16_Float;
    SceneColorDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target) | rhi::EImageUsage_t::Sampled;
    SceneColorDesc.Width = View.Width;
    SceneColorDesc.Height = View.Height;
    SceneColorDesc.Transient = true;
    SceneColorDesc.Name = "scene_color";
    B.SceneColor = Graph.createTexture(SceneColorDesc);

    // ---- 深度(瞬态, 仅几何/调试 Pass 使用) ----
    rdg::TextureDesc DepthDesc;
    DepthDesc.Format = rhi::EFormat::D32_Float;
    DepthDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::DepthStencil);
    DepthDesc.Width = View.Width;
    DepthDesc.Height = View.Height;
    DepthDesc.Transient = true;
    DepthDesc.Name = "depth";
    B.Depth = Graph.createTexture(DepthDesc);

    // ---- 阴影启用判定 + 阴影预算(B2): 前 min(MaxShadowedLights, 1) 盏
    //      CastShadow 方向光获得阴影图(v1 单图; 多图/多级联留扩展点),
    //      与 writeLightsUniforms 的授予序一致 ----
    uint32_t ShadowLightIndex = ~0u;
    uint32_t ShadowGranted = 0;
    uint32_t ShadowCasters = 0;
    uint32_t const ShadowBudget = std::min(Impl->Settings.MaxShadowedLights, 1u);
    for (uint32_t I = 0; I < Scene.lights().size(); ++I) {
        scene::LightComponent const& L = Scene.lights()[I];
        if (!(L.CastShadow && L.Type == scene::ELightType::Directional)) {
            continue;
        }
        if (ShadowGranted < ShadowBudget) {
            ShadowLightIndex = I;   // 取首个预算内投影光
            ++ShadowGranted;
        }
        ++ShadowCasters;
    }
    if (ShadowCasters > ShadowBudget && !Impl->ShadowBudgetLogged) {
        Impl->ShadowBudgetLogged = true;
        LOG_WARNING(LogSceneGraph,
                    "阴影预算: {} 盏投影方向光超出预算 {}(v1 单阴影图; 多图扩展点), 被忽略",
                    ShadowCasters - ShadowBudget, ShadowBudget);
    }
    B.ShadowEnabled = ShadowLightIndex != ~0u;
    B.ShadowLightIndex = ShadowLightIndex;
    if (B.ShadowEnabled) {
        // 比较采样器两条阴影路径共用(白图仅禁用路径需要)。
        Impl->ensureShadowCompareSampler();
        storeMat4ColumnMajor(
            Impl->computeLightViewProj(Scene, Scene.lights()[ShadowLightIndex].Direction),
            B.LightViewProj);

        rdg::TextureDesc ShadowDesc;
        ShadowDesc.Format = rhi::EFormat::D16_UNorm;
        ShadowDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::DepthStencil)
            | rhi::EImageUsage_t::Sampled;
        ShadowDesc.Width = B.ShadowMapSize;
        ShadowDesc.Height = B.ShadowMapSize;
        ShadowDesc.Transient = true;
        ShadowDesc.Name = "shadow_map";
        B.ShadowMap = Graph.createTexture(ShadowDesc);
    } else {
        // 禁用阴影: binding2 用设备级 1×1 D16 白图(一次性上传; 需在
        // 执行前完成 —— 上传在渲染通道外提交)。
        Impl->ensureShadowWhite();
    }

    // ---- 帧 UBO 写入(构建期, Pass 声明之前): 阴影 pass 先于几何 pass 执行,
    //      灯光 VP 必须在执行前就位; 每帧槽位映射指针直接 CPU 写入。 ----
    auto& Ubo = Impl->ensureFrameUbo(View.FrameSlot);
    if (Ubo.FrameMapped) {
        Impl->writePerFrameUniforms(View, Scene, Ubo.FrameMapped);
    }
    if (Ubo.LightsMapped) {
        Impl->writeLightsUniforms(Scene, Ubo.LightsMapped);
    }

    // ---- B2: 实例拍平 + 实例 SSBO 填充(构建期写入, 执行回调只读) ----
    for (scene::MeshComponent const& Mesh : Scene.meshes()) {
        scene::GpuMesh const* Gpu = Impl->Backend->meshes().get(Mesh.Mesh);
        if (!Gpu) {
            continue;   // 未注册网格无 GPU 数据
        }
        Impl::BuildContext::CpuInstance Inst;
        Inst.SsboIndex = static_cast<uint32_t>(B.Instances.size());
        Inst.VertexCount = Gpu->VertexCount;
        Inst.VertexOffset = Gpu->VertexOffset;
        Inst.IndexCount = Gpu->IndexCount;
        Inst.FirstIndex = Gpu->IndexOffset;
        Inst.Indexed = Gpu->Indexed;
        B.Instances.push_back(Inst);
    }
    B.InstanceCount = static_cast<uint32_t>(B.Instances.size());
    {
        uint64_t const Needed = std::max<uint64_t>(1, B.InstanceCount) * SceneInstanceStride;
        auto& InstSsb = Impl->ensureInstanceSsb(View.FrameSlot, Needed);
        if (InstSsb.Mapped) {
            auto* Out = reinterpret_cast<SceneInstanceData*>(InstSsb.Mapped);
            for (scene::MeshComponent const& Mesh : Scene.meshes()) {
                scene::GpuMesh const* Gpu = Impl->Backend->meshes().get(Mesh.Mesh);
                if (!Gpu) {
                    continue;
                }
                infra::Mat4f const Model = Mesh.LocalToWorld.toMatrix();
                storeMat4ColumnMajor(Model, Out->Model);
                Out->BaseColor = Mesh.BaseColor;
                // 网格 AABB 经 LocalToWorld 变换求世界中心/半径(球-视锥用)。
                infra::AABB const WorldBounds = Gpu->Bounds.transformed(Model);
                infra::Vec3f const Center = WorldBounds.center();
                Out->CenterRadius = {Center.x(), Center.y(), Center.z(),
                                     WorldBounds.extents().length()};
                Out->Misc = {Mesh.Mesh.Index, Mesh.CastShadow ? 1u : 0u, 0u, 0u};
                ++Out;
            }
        }
    }

    // ---- GPU 剔除实例数上限(评审修复): SSBO 已按全量实例写入; 此后把
    //      cull/dispatch/readback 消费口径钳到 MaxGpuCullInstances —— DrawArgs
    //      按固定上限分配, 实例数不再参与构图哈希(每帧重编/材质化击穿根因
    //      同模式), 超出上限的实例仅跳过 GPU 剔除(CPU 直绘路径不受影响)。
    if (B.InstanceCount > MaxGpuCullInstances) {
        if (!Impl->InstanceBudgetLogged) {
            Impl->InstanceBudgetLogged = true;
            LOG_WARNING(LogSceneGraph,
                        "GPU 剔除实例预算: {} 超出上限 {}; 超出部分跳过 GPU 剔除",
                        B.InstanceCount, MaxGpuCullInstances);
        }
        B.InstanceCount = MaxGpuCullInstances;
    }

    // ---- B2: cull count 读回(帧 N 复制 → 槽位复用帧读取; 首帧 0 跳过几何)。
    //      离线 MaxFramesInFlight=1 + 帧前 fence 等待 → 延迟恰 1 帧; 实时按
    //      槽位复用延迟(与时间戳读回同模式) ----
    {
        uint32_t Previous = 0;
        auto& Readback = Impl->ensureCountReadback(View.FrameSlot);
        if (Readback.Pending && Readback.Mapped) {
            uint32_t Value = 0;
            // 非 HostCoherent 后端回退路径的防御 invalidate(实际 no-op)。
            Readback.Buffer->invalidate(0, CullCountBytes);
            std::memcpy(&Value, Readback.Mapped, CullCountBytes);
            Previous = std::min(Value, B.InstanceCount);   // 截断到当前实例数
            Readback.Pending = false;
        }
        B.PreviousVisibleCount = Previous;
        // 本帧执行期会录制 count → 读回缓冲的复制(计划恒含该 pass); 提前置
        // Pending: 异常路径作废的复制只会留下陈旧值, 消费侧已按 InstanceCount
        // 截断且 args 帧首清零, 语义安全。
        Readback.Pending = true;
    }

    // ---- B2: cull / cluster 瞬态缓冲(全部 Transient, 帧图别名回收) ----
    {
        uint32_t const TilesX = (View.Width + ClusterTileSize - 1) / ClusterTileSize;
        uint32_t const TilesY = (View.Height + ClusterTileSize - 1) / ClusterTileSize;
        B.TilesX = TilesX;
        B.TilesY = TilesY;
        B.ClusterCount = TilesX * TilesY * ClusterSliceCount;

        rdg::BufferDesc Desc;
        // 固定上限容量(评审修复): Size 不再随实例数变化, 构图哈希稳定。
        Desc.Size = static_cast<uint64_t>(MaxGpuCullInstances) * SceneDrawArgsStride;
        // TransferDst: cull_clear 的 vkCmdFillBuffer 目标缓冲必须携带该用法。
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage)
            | rhi::EBufferUsage_t::Indirect | rhi::EBufferUsage_t::TransferDst;
        Desc.Transient = true;
        Desc.Name = "cull_args";
        B.DrawArgs = Graph.createBuffer(Desc);

        Desc.Size = CullCountBytes;
        // TransferSrc = count 读回复制源; TransferDst = fillBuffer 清零目标。
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage)
            | rhi::EBufferUsage_t::TransferSrc | rhi::EBufferUsage_t::TransferDst;
        Desc.Transient = true;
        Desc.Name = "cull_count";
        B.CountBuffer = Graph.createBuffer(Desc);

        Desc.Size = static_cast<uint64_t>(B.ClusterCount) * ClusterOffsetStride;
        Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage);
        Desc.Transient = true;
        Desc.Name = "cluster_offsets";
        B.ClusterOffsets = Graph.createBuffer(Desc);

        Desc.Size = static_cast<uint64_t>(B.ClusterCount) * ClusterMaxLightsPerCluster * ClusterLightIndexStride;
        Desc.Name = "cluster_light_list";
        B.LightIndexList = Graph.createBuffer(Desc);
    }

    // ---- Bloom 半分辨率 ping-pong(RGBA16F 瞬态) ----
    if (B.BloomEnabled) {
        uint32_t const BloomWidth = std::max(1u, View.Width / 2);
        uint32_t const BloomHeight = std::max(1u, View.Height / 2);
        rdg::TextureDesc BloomDesc;
        BloomDesc.Format = rhi::EFormat::RGBA16_Float;
        BloomDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target) | rhi::EImageUsage_t::Sampled;
        BloomDesc.Width = BloomWidth;
        BloomDesc.Height = BloomHeight;
        BloomDesc.Transient = true;
        BloomDesc.Name = "bloom_a";
        B.BloomA = Graph.createTexture(BloomDesc);
        BloomDesc.Name = "bloom_b";
        B.BloomB = Graph.createTexture(BloomDesc);
    }

    // ---- UI 上传(在 build 内、执行器之外完成; 与录制同线程) ----
    // 多列表: prepare(span) 合并进同一 VB/IB; ReuseUIBuffers = 所有列表 !Changed。
    if (UISubmission != nullptr && !UISubmission->DrawLists.empty()) {
        std::span<ui::UIDrawList const> const Lists(UISubmission->DrawLists.data(),
                                                    UISubmission->DrawLists.size());
        bool const ReuseUIBuffers = std::all_of(Lists.begin(), Lists.end(),
                                                [](ui::UIDrawList const& L) { return !L.Changed; });
        B.UILists = Lists;
        B.UIPrepared = Impl->Backend->ui().prepare(Lists, ReuseUIBuffers);
    }

    // ---- Pass 注册表(声明序 = 注册序; RDG 按资源依赖拓扑) ----
    ScenePassDeclare Declare{
        Graph, *Impl->Backend, Impl->Settings, View, Scene,
        B.SceneColor, B.Depth, Backbuffer, B.ShadowMap, B.BloomA, B.BloomB,
        B.ShadowEnabled, B.BloomEnabled, B.LightViewProj,
    };
    for (std::unique_ptr<IScenePass> const& Pass : Impl->Passes) {
        Pass->declare(Declare);
    }
}

void SceneRenderGraph::invalidateDeviceResources() noexcept
{
    Impl->ScenePipeline.reset();
    Impl->DebugPipeline.reset();
    Impl->ShadowPipeline.reset();
    Impl->BloomBrightPipeline.reset();
    Impl->BloomBlurPipeline.reset();
    Impl->CullPipeline.reset();
    Impl->ClusterPipeline.reset();
    Impl->CompositePipelineCache.clear();
    Impl->Set0Layout.reset();
    Impl->PipelineLayout.reset();
    Impl->SceneSet1Layout.reset();
    Impl->GeometryPipelineLayout.reset();
    Impl->CullSet0Layout.reset();
    Impl->CullSet1Layout.reset();
    Impl->CullPipelineLayout.reset();
    Impl->ClusterSet0Layout.reset();
    Impl->ClusterSet1Layout.reset();
    Impl->ClusterPipelineLayout.reset();
    Impl->ShadowSet0Layout.reset();
    Impl->ShadowPipelineLayout.reset();
    Impl->BloomSet0Layout.reset();
    Impl->BloomPipelineLayout.reset();
    Impl->BloomLinearSampler.reset();
    Impl->ShadowWhiteImage.reset();
    Impl->ShadowWhiteView.reset();
    Impl->ShadowCompareSampler.reset();
    // 评审修复: 白图 staging 随设备失效一并作废(此前漏清 —— 新设备上挂起
    // 标记残留 false, 白图永不重传, 阴影禁用路径采样未定义深度)。
    Impl->ShadowWhiteStaging.reset();
    Impl->WhiteUploadPending = false;
    Impl->BloomBindGroups.clear();
    Impl->CullSet1Groups.clear();
    Impl->ClusterSet1Groups.clear();
    Impl->GeometrySet1Groups.clear();
    Impl->FrameUboRing.clear();
    Impl->DebugVbRing.clear();
    Impl->InstanceSsbRing.clear();
    Impl->CountReadbackRing.clear();
}

void SceneRenderGraph::onFrameRecordingReset() noexcept
{
    // 白图上传已随本帧命令列表作废: 重新挂起(前提: 白图资源尚在; 若设备
    // 已失效, invalidateDeviceResources 已整体重建, 由 ensureShadowWhite 重来)。
    if (Impl->ShadowWhiteStaging && Impl->ShadowWhiteImage) {
        Impl->WhiteUploadPending = true;
    }
}

} // namespace pictor::mirfak::render
