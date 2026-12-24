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
//   white_upload 可选(WhiteUploadPending: 首帧/重挂起帧): 设备级阴影白图
//               Undefined→CopyDst→ShaderReadOnly 上传(2 字节持久 staging);
//               与 geometry 经 white_upload_sync 瞬态缓冲显式依赖(评审修复
//               2026-12-24: 此前无资源访问, 仅靠声明序 + Kahn 稳定序排在
//               geometry 前, 属隐式约定)。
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
#include <mirfak/material/MaterialBinder.hpp>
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
#include <chrono>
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
        // ---- #7 CSM: 级联阴影每帧数据 ----
        uint32_t                                 CascadeCount{0};
        std::array<std::array<float, 16>, MaxShadowCascades> CsmViewProj{};
        std::array<float, 4>                      CascadeSplits{};
        uint32_t                                 ShadowCellSize{0};   // 图集单元格纹素
        // ---- #10 SSAO/TAA 每帧数据 ----
        bool          SsaoEnabled{false};
        bool          TaaEnabled{false};
        bool          SsrEnabled{false};
        rdg::ResourceId PostSync{rdg::InvalidId};    // 后处理链排序 token(ssao→blur→ssr→taa→composite)
        bool          TaaOutputUsed{false};          // HdrOutput = TAA 设备纹理(否则 SceneColor)
        std::shared_ptr<rhi::RImageView> TaaReadHistory;   // 本帧历史读取视图
        std::shared_ptr<rhi::RImageView> TaaWriteHistory;  // 本帧历史写入视图
        rdg::ResourceId ProbeCaptureRT{rdg::InvalidId};    // #13 探头捕获 RT
        rdg::ResourceId ProbeCaptureDepth{rdg::InvalidId}; // #13 探头捕获深度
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
            // H9 材质接线: 有效 = 材质化(几何 pass 按材质分组 CPU 直绘, 跳过
            // GPU 剔除间接路径)。
            material::MaterialInstanceHandle Material{};
            bool Transparent{false};     // 半透明(透明 pass; #3)
            float ViewDepth{0.0f};       // 相机前向视深(透明排序用)
        };
        std::vector<CpuInstance> Instances;
        uint32_t                 InstanceCount{0};
        // H9 材质接线: 材质化实例索引(指向 Instances, 按材质句柄排序; 几何
        // pass 按此顺序 CPU 直绘, 每材质 set2 绑定一次)。
        std::vector<uint32_t>    MaterializedInstances;
        // #3 透明: 透明实例索引(按视深后→前排序; 透明 pass 消费)。
        std::vector<uint32_t>    TransparentSorted;
        // 评审修复(2026-12-24): 钳制前的全量实例数 —— GPU 剔除预算钳制后
        // InstanceCount 变小, 但 SSBO 仍含全量实例; recordGeometry 以此为界
        // 对预算外索引网格做 CPU 直绘兜底(见 recordGeometry)。
        uint32_t                 FullInstanceCount{0};
        uint32_t                 PreviousVisibleCount{0};   // 上一帧读回(首帧 0 → 跳过几何)
        bool                     CullClearFailed{false};    // fillBuffer 清零失败 → 本帧跳过 indirect(评审修复)
        rdg::ResourceId          DrawArgs{rdg::InvalidId};       // 5×u32×maxInstances
        rdg::ResourceId          CountBuffer{rdg::InvalidId};    // 1×u32
        rdg::ResourceId          ClusterOffsets{rdg::InvalidId}; // uint/cluster(计数)
        rdg::ResourceId          LightIndexList{rdg::InvalidId}; // clusterCount×32
        // 评审修复(2026-12-24): 白图上传同步 token(16B 瞬态缓冲)——
        // WhiteUploadPass 声明 write、采样白图的 geometry pass 声明 read,
        // 使"上传先于采样"成为显式 RDG 拓扑依赖(此前仅靠声明序 + Kahn
        // 稳定序, 属隐式约定; 见 declareWhiteUpload/declareGeometry)。
        rdg::ResourceId          WhiteUploadSync{rdg::InvalidId};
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
        std::shared_ptr<rhi::RBuffer> LightsBuffer;     // 9232B
        uint8_t* LightsMapped{nullptr};
        std::shared_ptr<rhi::RBuffer> CsmBuffer;        // 288B(#7 CSM UBO)
        uint8_t* CsmMapped{nullptr};
        std::shared_ptr<rhi::RBuffer> ProbeBuffer;       // 144B(#13 探头 UBO)
        uint8_t* ProbeMapped{nullptr};
        std::shared_ptr<rhi::RBuffer> CaptureBuffer;     // 帧 UBO 尺寸(#13 捕获面相机)
        uint8_t* CaptureMapped{nullptr};
        std::shared_ptr<rhi::RBindGroup> CaptureBindGroup;   // 捕获面 set0(b0 = 捕获 UBO)
        std::shared_ptr<rhi::RBindGroup> BindGroup;
        uintptr_t BindGroupShadowViewKey{~0ull};        // 缓存键 = ShadowView.get()
        std::shared_ptr<rhi::RBindGroup> ShadowBindGroup;   // 阴影 pass 专用(binding3 CSM UBO)
        std::shared_ptr<rhi::RBindGroup> CullSet0Group;     // cull compute set0(帧 UBO)
        std::shared_ptr<rhi::RBindGroup> ClusterSet0Group;  // cluster compute set0(帧+灯光 UBO)
    };
    std::vector<FrameUboSlot> FrameUboRing;

    // ---- W6-2 降雨: 每槽位液滴 SSBO + 参数 UBO(槽位 fence 退休保证覆写
    //      安全; 液滴位置为槽位内的跨帧持久状态, 帧内按 DeltaSeconds 推进) ----
    struct RainSlot
    {
        std::shared_ptr<rhi::RBuffer> Drops;         // 32B × Capacity(Storage, CPUToGPU)
        uint8_t* DropsMapped{nullptr};
        uint64_t DropCapacity{0};                    // 已分配液滴数
        std::shared_ptr<rhi::RBuffer> Uniforms;      // 48B(RainUniforms 布局)
        uint8_t* UniformsMapped{nullptr};
        std::shared_ptr<rhi::RBindGroup> Set0;       // {帧 UBO, RainUniforms, Drops}
    };
    std::vector<RainSlot> RainRing;
    std::chrono::steady_clock::time_point RainLastFrameTime{};
    bool RainLastFrameTimeValid{false};
    std::shared_ptr<rhi::RBindGroupLayout> RainSet0Layout;
    std::shared_ptr<rhi::RPipelineLayout>  RainPipelineLayout;
    std::shared_ptr<rhi::RPipeline>        RainPipeline;
    std::shared_ptr<rhi::RBindGroup>       RainLastSet0;   // 缓存键(帧 UBO 视图指针)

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
    // 深度预 pass 管线(深度预填, 无片元; 几何 pass 转 Equal + 关写入)。
    std::shared_ptr<rhi::RPipeline> DepthPrepassPipeline;
    // 透明 pass 管线(alpha 混合, 深度测试开/写入关)。
    std::shared_ptr<rhi::RPipeline> TransparentPipeline;

    // H9-1 材质化管线缓存: 键 = 材质模板着色器名(scene_unlit 走 ScenePipeline,
    // 其余内建材质着色器如 sponza 按名惰性创建; 布局与几何管线同一对象,
    // 渲染状态与 ScenePipeline 一致 —— 深度预 pass 后 Equal 比较)。
    std::unordered_map<std::string, std::shared_ptr<rhi::RPipeline>> MaterialPipelineCache;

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

    // ---- H9 材质接线: 固定材质集合(set2)与默认材质资源 ----
    // 材质集合布局取 scene_unlit 清单的 MaterialLayoutEntries(着色器固定 →
    // 布局固定 → 几何管线唯一); 材质绑定组由 MaterialBinder 按同一清单
    // 布局产出, 二者条目一致(布局兼容/后端按兼容性哈希去重)。
    std::shared_ptr<rhi::RBindGroupLayout> MaterialSet2Layout;
    std::shared_ptr<rhi::RBuffer>          DefaultMaterialUbo;      // 64B 零值(CPUToGPU 持久映射)
    std::shared_ptr<rhi::RImage>           DefaultAlbedo;           // 1×1 白
    std::shared_ptr<rhi::RImageView>       DefaultAlbedoView;
    std::shared_ptr<rhi::RImage>           DefaultNormal;           // 1×1 (0.5,0.5,1)
    std::shared_ptr<rhi::RImageView>       DefaultNormalView;
    std::shared_ptr<rhi::RImage>           DefaultOrm;              // 1×1 (metallic=0, roughness=1)
    std::shared_ptr<rhi::RImageView>       DefaultOrmView;
    std::shared_ptr<rhi::RSampler>         DefaultMaterialSampler;  // Linear + Repeat
    std::shared_ptr<rhi::RBindGroup>       DefaultMaterialGroup;
    // 挂起的默认纹理上传(帧内录制, 与白图上传同模式): {图像, staging, 宽, 高, 层数}。
    struct DefaultTexUpload
    {
        std::shared_ptr<rhi::RImage> Image;
        std::shared_ptr<rhi::RBuffer> Staging;
        uint32_t Width{0};
        uint32_t Height{0};
        uint32_t LayerCount{1};
    };
    std::vector<DefaultTexUpload> PendingDefaultUploads;

    // ---- #9 IBL: 环境立方图 + BRDF LUT(启动帧一次性 compute 生成) ----
    std::shared_ptr<rhi::RBindGroupLayout> IblComputeLayout;    // set0 = binding0 StorageTexture
    std::shared_ptr<rhi::RPipelineLayout>  IblComputePipelineLayout;
    std::shared_ptr<rhi::RPipeline>        BrdfLutPipeline;
    std::shared_ptr<rhi::RPipeline>        EnvCubemapPipeline;
    std::shared_ptr<rhi::RImage>           BrdfLutImage;        // 256×256 RG16F
    std::shared_ptr<rhi::RImageView>       BrdfLutView;
    std::shared_ptr<rhi::RBindGroup>       BrdfLutComputeGroup;
    bool                                   BrdfLutPending{false};
    std::shared_ptr<rhi::RImage>           EnvCubeImage;        // 64×64×6 RGBA16F, 4 mips
    std::shared_ptr<rhi::RImageView>       EnvCubeView;         // compute 写视图(仅 mip 0)
    std::shared_ptr<rhi::RImageView>       EnvSampleView;       // 采样视图(全 mip; 帧绑定组)
    std::shared_ptr<rhi::RBindGroup>       EnvComputeGroup;
    bool                                   EnvPending{false};
    std::array<float, 3>                   EnvSunDir{0.3f, 1.0f, 0.2f};
    float                                  EnvSunIntensity{4.0f};
    std::shared_ptr<rhi::RSampler>         IblSampler;          // Linear + ClampToEdge + Mip
    // 生成完成前的兜底(1×1 黑立方图/黑 LUT → IBL 贡献为 0)。
    std::shared_ptr<rhi::RImage>           DefaultEnvCube;
    std::shared_ptr<rhi::RImageView>       DefaultEnvCubeView;
    std::shared_ptr<rhi::RImage>           DefaultLut;
    std::shared_ptr<rhi::RImageView>       DefaultLutView;

    // ---- #10 后处理: SSAO + TAA ----
    std::shared_ptr<rhi::RSampler>         DepthSampler;        // Nearest + ClampToEdge
    std::shared_ptr<rhi::RBindGroupLayout> SsaoLayout;          // {b0 UBO, b1 CIS, b2 StorageImage}
    std::shared_ptr<rhi::RPipelineLayout>  SsaoPipelineLayout;
    std::shared_ptr<rhi::RPipeline>        SsaoPipeline;
    std::shared_ptr<rhi::RBindGroupLayout> SsaoBlurLayout;      // {b0 SI, b1 SI}
    std::shared_ptr<rhi::RPipelineLayout>  SsaoBlurPipelineLayout;
    std::shared_ptr<rhi::RPipeline>        SsaoBlurPipeline;
    std::shared_ptr<rhi::RBindGroupLayout> TaaLayout;           // {b0 UBO, b1 CIS, b2 CIS, b3 CIS, b4 SI, b5 SI}
    std::shared_ptr<rhi::RPipelineLayout>  TaaPipelineLayout;
    std::shared_ptr<rhi::RPipeline>        TaaPipeline;
    // #12 SSR: {b0 UBO, b1 CIS, b2 CIS, b3 SI} + 设备输出纹理。
    std::shared_ptr<rhi::RBindGroupLayout> SsrLayout;
    std::shared_ptr<rhi::RPipelineLayout>  SsrPipelineLayout;
    std::shared_ptr<rhi::RPipeline>        SsrPipeline;
    std::shared_ptr<rhi::RImage>           SsrImage;
    std::shared_ptr<rhi::RImageView>       SsrView;
    uint32_t SsrWidth{0};
    uint32_t SsrHeight{0};
    // #13 反射探头: 探头数组纹理(6×N 层 2D 数组, RGBA16F)+ 捕获 RT 尺寸。
    std::shared_ptr<rhi::RImage>           ProbeArrayImage;
    std::shared_ptr<rhi::RImageView>       ProbeArrayView;
    uint32_t ProbeLayerCount{0};
    uint32_t ProbeCaptureSize{128};
    std::array<std::shared_ptr<rhi::RImage>, 2>     TaaHistoryImages;
    std::array<std::shared_ptr<rhi::RImageView>, 2> TaaHistoryViews;
    std::array<bool, 2>                            TaaHistoryValid{false, false};
    uint32_t TaaHistoryParity{0};
    // SSAO/TAA 输出为设备级纹理 + 手工屏障(RDG 瞬态纹理的存储图写入路径
    // 实测不可靠, 与 env/LUT 同模式; RDG 侧仅保留排序 token)。
    std::shared_ptr<rhi::RImage>     SsaoImage;
    std::shared_ptr<rhi::RImageView> SsaoView;
    std::shared_ptr<rhi::RImage>     SsaoBlurImage;
    std::shared_ptr<rhi::RImageView> SsaoBlurView;
    uint32_t SsaoWidth{0};
    uint32_t SsaoHeight{0};
    std::shared_ptr<rhi::RImage>     TaaOutputImage;
    std::shared_ptr<rhi::RImageView> TaaOutputView;
    uint32_t TaaOutputWidth{0};
    uint32_t TaaOutputHeight{0};
    // TAA 重投影状态(每帧更新; 写入帧 UBO)。
    std::array<float, 16> PrevViewProj{};
    float PrevJitterX{0.0f};
    float PrevJitterY{0.0f};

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
    std::vector<std::pair<std::tuple<uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t>,
                          std::shared_ptr<rhi::RBindGroup>>> BloomBindGroups;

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
    // 深度预 pass(深度预填: 几何 pass 转 Equal 比较 + 关写入, 消除 overdraw)。
    struct DepthPrepassPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit DepthPrepassPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "DepthPrepassPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareDepthPrepass(D); }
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
    // 透明 pass(不透明几何之后: 深度只读、后→前、alpha 混合)。
    struct TransparentPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit TransparentPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "TransparentPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareTransparent(D); }
    };
    // W6-2 降雨 pass(雨滴实例化绘制; 模拟/上传在录制线程帧内完成)。
    struct RainPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit RainPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "RainPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareRain(D); }
    };
    // #10 SSAO(半分辨率 compute)。
    struct SsaoPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit SsaoPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "SsaoPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareSsao(D); }
    };
    // #10 SSAO 模糊(邻近平均)。
    struct SsaoBlurPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit SsaoBlurPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "SsaoBlurPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareSsaoBlur(D); }
    };
    // #10 TAA(相机重投影 + 历史混合)。
    struct TaaPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit TaaPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "TaaPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareTaa(D); }
    };
    // #12 屏幕空间反射(视空间 raymarch)。
    struct SsrPass final : IScenePass
    {
        Impl* Owner{nullptr};
        explicit SsrPass(Impl* InOwner) : Owner(InOwner) {}
        std::string_view name() const override { return "SsrPass"; }
        void declare(ScenePassDeclare& D) override { Owner->declareSsr(D); }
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
        Passes.push_back(std::make_unique<DepthPrepassPass>(this));
        Passes.push_back(std::make_unique<GeometryPass>(this));
        Passes.push_back(std::make_unique<TransparentPass>(this));
        Passes.push_back(std::make_unique<DebugLinesPass>(this));
        // W6-2 降雨: 在调试线之后、后处理之前 —— 深度只读 + alpha 混合叠加,
        // Bloom/TAA 能把雨丝纳入后处理链。
        Passes.push_back(std::make_unique<RainPass>(this));
        Passes.push_back(std::make_unique<SsaoPass>(this));
        Passes.push_back(std::make_unique<SsaoBlurPass>(this));
        Passes.push_back(std::make_unique<SsrPass>(this));
        Passes.push_back(std::make_unique<TaaPass>(this));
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
        // #7 CSM UBO(4 级联 VP + 切片 + 图集参数)。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneCsmUboBinding,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
            {},
        });
        // #9 IBL: 环境立方图 + BRDF LUT 组合采样器(Pixel)。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneEnvBinding,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneBrdfLutBinding,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        // #13 反射探头: 探头数据 UBO + 探头数组 CIS。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneProbeUboBinding,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex) | rhi::EShaderStage_t::Pixel,
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneProbeArrayBinding,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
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
        // 模型矩阵(0..80)与级联索引(ShadowPushCascadeOffset..+4)同属 Vertex
        // 阶段: Vulkan 要求同一 stageFlags 只能出现一段(push constant 区间
        // VUID-...-pPushConstantRanges-00292), 合并为单段 [0, 偏移+4)。
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            0,
            ShadowPushCascadeOffset + static_cast<uint32_t>(sizeof(uint32_t)),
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

    /** @brief 阴影前级布局: set0(binding3 = CSM UBO, Vertex)+ push(Vertex,
     *         0..80 = 模型, 80..84 = 级联索引)。 */
    bool ensureShadowLayout()
    {
        if (ShadowPipelineLayout && ShadowSet0Layout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            SceneCsmUboBinding,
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
        // 模型矩阵(0..80)与级联索引(ShadowPushCascadeOffset..+4)同属 Vertex
        // 阶段: Vulkan 要求同一 stageFlags 只能出现一段(push constant 区间
        // VUID-...-pPushConstantRanges-00292), 合并为单段 [0, 偏移+4)。
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
            0,
            ShadowPushCascadeOffset + static_cast<uint32_t>(sizeof(uint32_t)),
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

    /** @brief 几何管线布局: set0 共享 + set1(实例 SSBO + cluster) + set2(材质
     *         集合, H9 材质接线; 着色器无材质集合时退化为 2 集合)。 */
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
        if (ensureMaterialSet2Layout()) {
            LayoutDesc.BindGroupLayouts = {Set0Layout, SceneSet1Layout, MaterialSet2Layout};
        } else {
            LayoutDesc.BindGroupLayouts = {Set0Layout, SceneSet1Layout};
        }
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
        // #10: binding2 = AO(composite 消费; bright/blur 着色器不使用)。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            2,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        // #11: binding3 = 深度 CIS(雾), binding4 = 帧 UBO(雾参数)。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            3,
            rhi::EDescriptorType::CombinedImageSampler,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            4,
            rhi::EDescriptorType::UniformBuffer,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Pixel),
            {},
        });
        // #12: binding5 = SSR 反射 CIS。
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            5,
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
            // 顶点布局: VertexPositionNormalColor(位置 0/12, 法线 12/12,
            // 颜色 24/16, UV 40/8; v2 = 48B)。
            Desc.VertexInput.Buffers = {rhi::VertexBufferLayout{0, SceneVertexStride, rhi::EVertexInputRate::PerVertex}};
            Desc.VertexInput.Attributes = {
                rhi::VertexAttribute{0, 0, 0, rhi::EVertexFormat::Float3},
                rhi::VertexAttribute{1, 0, 12, rhi::EVertexFormat::Float3},
                rhi::VertexAttribute{2, 0, 24, rhi::EVertexFormat::Float4},
                rhi::VertexAttribute{3, 0, 40, rhi::EVertexFormat::Float2},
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
        // 深度预 pass 后: 比较转 Equal(同一 VS → 位精确深度), 写入关闭
        // (预 pass 已填深度, 再写无意义; 关写省带宽且 Equal 下语义不变)。
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = false;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Equal;
        Desc.DebugName = "scene_unlit_pipeline";
        ScenePipeline = Device.createGraphicsPipeline(Desc);
        if (!ScenePipeline) {
            LOG_ERROR(LogSceneGraph, "scene_unlit 管线创建失败");
        }
        return ScenePipeline;
    }

    /**
     * @brief 材质化管线(按着色器名缓存; H9-1): 与 ScenePipeline 同一布局/
     *        渲染状态, 仅替换着色器模块 —— 供材质模板使用内建材质着色器
     *        (如自 GLSL 翻译的 sponza)的实例按着色器分组直绘。
     * @note 深度预 pass 与几何 pass 的顶点变换公式一致(同一 SSBO 实例路径),
     *       深度 Equal 比较对任意材质着色器同样成立。
     */
    std::shared_ptr<rhi::RPipeline> ensureMaterialPipeline(std::string_view ShaderName)
    {
        std::string const Key(ShaderName);
        auto const It = MaterialPipelineCache.find(Key);
        if (It != MaterialPipelineCache.end()) {
            return It->second;
        }
        if (!ensureGeometryPipelineLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, ShaderName, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, ShaderName, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            LOG_ERROR(LogSceneGraph, "材质着色器 '{}' 缺失, 管线创建中止", Key);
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
        // 材质化实例不进深度预 pass(其片元可能 alpha discard, 预 pass 无法
        // 裁剪): 本管线自行 Less 测试并写深度, 几何 pass 前不预填这些实例的
        // 深度, 裁掉的部分才能露出后面的几何体(否则 Equal 比较会把背景盖成清屏色)。
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = Key + "_material_pipeline";
        auto Pipeline = Device.createGraphicsPipeline(Desc);
        if (!Pipeline) {
            LOG_ERROR(LogSceneGraph, "材质管线 '{}' 创建失败", Key);
            return nullptr;
        }
        MaterialPipelineCache.emplace(Key, Pipeline);
        return Pipeline;
    }

    /** @brief 深度预 pass 管线: scene_unlit.vert 无片元, D32, Less + 写入。 */
    std::shared_ptr<rhi::RPipeline> ensureDepthPrepassPipeline()
    {
        if (DepthPrepassPipeline) {
            return DepthPrepassPipeline;
        }
        if (!ensureGeometryPipelineLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::SceneUnlitShader, rhi::EShaderStage_t::Vertex);
        if (!Vs) {
            LOG_ERROR(LogSceneGraph, "scene_unlit 着色器缺失, 深度预 pass 管线创建中止");
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = GeometryPipelineLayout;
        Desc.Rendering.ColorAttachmentCount = 0;      // 无颜色附件(深度预填)
        Desc.Rendering.DepthFormat = rhi::EFormat::D32_Float;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};
        // 着色器静态声明 ATTRIBUTE0..3(仅位置被使用) —— 顶点输入布局必须覆盖
        // 全部 Location, 否则校验层报 VUID-VkGraphicsPipelineCreateInfo-Input-07904。
        SceneVertexInput{}.apply(Desc);
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::TriangleList;
        Desc.Rasterizer.Cull = rhi::ECullMode::Back;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::CounterClockwise;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = true;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.DebugName = "scene_depth_prepass_pipeline";
        DepthPrepassPipeline = Device.createGraphicsPipeline(Desc);
        if (!DepthPrepassPipeline) {
            LOG_ERROR(LogSceneGraph, "深度预 pass 管线创建失败");
        }
        return DepthPrepassPipeline;
    }

    /** @brief 透明 pass 管线: scene_unlit + alpha 混合, 深度测试开/写入关。 */
    std::shared_ptr<rhi::RPipeline> ensureTransparentPipeline()
    {
        if (TransparentPipeline) {
            return TransparentPipeline;
        }
        if (!ensureGeometryPipelineLayout()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::SceneUnlitShader, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, shaders::SceneUnlitShader, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            LOG_ERROR(LogSceneGraph, "scene_unlit 着色器缺失, 透明管线创建中止");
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
        Desc.DepthStencil.DepthWrite = false;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        // 标准 alpha 混合: srcAlpha / 1-srcAlpha(Color), One/1-srcAlpha(Alpha)。
        Desc.Blend.Attachments[0].Enable = true;
        Desc.Blend.Attachments[0].Color = {rhi::EBlendFactor::SrcAlpha, rhi::EBlendFactor::OneMinusSrcAlpha};
        Desc.Blend.Attachments[0].Alpha = {rhi::EBlendFactor::One, rhi::EBlendFactor::OneMinusSrcAlpha};
        Desc.DebugName = "scene_transparent_pipeline";
        TransparentPipeline = Device.createGraphicsPipeline(Desc);
        if (!TransparentPipeline) {
            LOG_ERROR(LogSceneGraph, "透明管线创建失败");
        }
        return TransparentPipeline;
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
        // scene_depth 着色器的 SPIR-V 经 DCE 只保留 ATTRIBUTE0(其余输入未被
        // 使用被裁掉): 输入布局只声明位置, 避免"attribute not consumed"警告。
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
        if (S.FrameBuffer && S.LightsBuffer && S.CsmBuffer && S.ProbeBuffer && S.CaptureBuffer) {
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
                LOG_ERROR(LogSceneGraph, "灯光 UBO(9232B)创建失败(槽位 {})", Slot);
            }
        }
        if (!S.CsmBuffer) {
            // #7 CSM UBO(288B, 每槽位)。
            rhi::BufferDescriptor Desc;
            Desc.Size = sizeof(SceneCsmUniforms);
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_csm_ubo";
            S.CsmBuffer = Device.createBuffer(Desc);
            if (S.CsmBuffer) {
                S.CsmMapped = static_cast<uint8_t*>(S.CsmBuffer->map(0, sizeof(SceneCsmUniforms)));
            } else {
                LOG_ERROR(LogSceneGraph, "CSM UBO(288B)创建失败(槽位 {})", Slot);
            }
        }
        if (!S.ProbeBuffer) {
            // #13 探头 UBO(144B, 每槽位)。
            rhi::BufferDescriptor Desc;
            Desc.Size = sizeof(SceneProbesUniforms);
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_probe_ubo";
            S.ProbeBuffer = Device.createBuffer(Desc);
            if (S.ProbeBuffer) {
                S.ProbeMapped = static_cast<uint8_t*>(S.ProbeBuffer->map(0, sizeof(SceneProbesUniforms)));
            } else {
                LOG_ERROR(LogSceneGraph, "探头 UBO(144B)创建失败(槽位 {})", Slot);
            }
        }
        if (!S.CaptureBuffer) {
            // #13 捕获面 UBO(帧 UBO 尺寸, 每槽位; 捕获 pass 录制期写入)。
            rhi::BufferDescriptor Desc;
            Desc.Size = FrameUboBytes;
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_capture_ubo";
            S.CaptureBuffer = Device.createBuffer(Desc);
            if (S.CaptureBuffer) {
                S.CaptureMapped = static_cast<uint8_t*>(S.CaptureBuffer->map(0, FrameUboBytes));
            } else {
                LOG_ERROR(LogSceneGraph, "捕获 UBO 创建失败(槽位 {})", Slot);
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
        if (!ensureSharedLayout() || !S.FrameBuffer || !S.LightsBuffer || !S.CsmBuffer
            || !S.ProbeBuffer) {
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
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneCsmUboBinding, 0,
            rhi::BufferBinding{S.CsmBuffer, 0, sizeof(SceneCsmUniforms)}});
        // #9 IBL: 环境/BRDF(生成完成前绑 1×1 黑兜底, 贡献为 0)。
        std::shared_ptr<rhi::RImageView> EnvView = EnvSampleView ? EnvSampleView : DefaultEnvCubeView;
        std::shared_ptr<rhi::RImageView> LutView = BrdfLutView ? BrdfLutView : DefaultLutView;
        if (!EnvView || !LutView || !ensureIblSampler()) {
            LOG_ERROR(LogSceneGraph, "帧 bind group: IBL 兜底资源缺失");
            return nullptr;
        }
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneEnvBinding, 0, rhi::CombinedImageSamplerBinding{EnvView, IblSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneBrdfLutBinding, 0, rhi::CombinedImageSamplerBinding{LutView, IblSampler}});
        // #13 反射探头: 数据 UBO + 探头数组(无探头时绑环境数组兜底, Count=0
        // 片元走程序化环境路径, 描述符仅需有效)。
        std::shared_ptr<rhi::RImageView> const ProbeView = ProbeArrayView ? ProbeArrayView : EnvView;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneProbeUboBinding, 0,
            rhi::BufferBinding{S.ProbeBuffer, 0, sizeof(SceneProbesUniforms)}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneProbeArrayBinding, 0, rhi::CombinedImageSamplerBinding{ProbeView, IblSampler}});
        Desc.DebugName = "scene_frame_bindgroup";
        S.BindGroup = Backend->device().createBindGroup(Desc);
        if (!S.BindGroup) {
            LOG_ERROR(LogSceneGraph, "帧 bind group 创建失败");
        } else {
            S.BindGroupShadowViewKey = Key;
        }
        return S.BindGroup;
    }

    /** @brief 阴影 pass set0 绑定组(binding3 = CSM UBO; 每槽位缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureShadowBindGroup(FrameUboSlot& S)
    {
        if (!ensureShadowLayout() || !S.CsmBuffer) {
            return nullptr;
        }
        if (S.ShadowBindGroup) {
            return S.ShadowBindGroup;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = ShadowSet0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{
            SceneCsmUboBinding, 0,
            rhi::BufferBinding{S.CsmBuffer, 0, sizeof(SceneCsmUniforms)}});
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
        // 评审修复(2026-12-24): 早退判据纳入 staging 就绪状态 —— 原判据只查
        // 视图与采样器: staging 创建/映射失败后 ShadowWhiteView 已就绪, 后续
        // 调用恒走早退 true 而不再重试, 白图保持 Undefined 被采样(阴影禁用
        // 路径采样未定义深度), 失败告警一次后永久静默跳过。staging 存在即
        // 代表"已挂起上传或上传已完成", 缺失则落到下方创建路径重试。
        if (ShadowWhiteView && ShadowCompareSampler && ShadowWhiteStaging) {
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
                // 创建失败: 返回 false 保留下次调用重试(早退判据已含 staging,
                // 不会再被"视图已就绪"短路)。
                LOG_ERROR(LogSceneGraph, "阴影白图 staging 创建失败");
                return false;
            }
            void* Mapped = ShadowWhiteStaging->map(0, 2);
            if (!Mapped) {
                // 评审修复(2026-12-24): 映射失败的半成品 staging 必须作废 ——
                // 否则早退判据(非空即就绪)会把它当作"已就绪", 上传永不挂起,
                // 白图保持 Undefined(永久静默跳过)。
                LOG_ERROR(LogSceneGraph, "阴影白图 staging 映射失败");
                ShadowWhiteStaging.reset();
                return false;
            }
            static_cast<uint8_t*>(Mapped)[0] = 0xFF;
            static_cast<uint8_t*>(Mapped)[1] = 0xFF;
            ShadowWhiteStaging->unmap();
            WhiteUploadPending = true;
        }
        return true;
    }

    // ========================================================================
    // H9 材质接线: 固定材质集合布局 / 默认材质资源 / 默认材质绑定组
    // ========================================================================

    /** @brief 材质集合布局(取 scene_unlit 清单 MaterialLayoutEntries; 固定)。 */
    bool ensureMaterialSet2Layout()
    {
        if (MaterialSet2Layout) {
            return true;
        }
        shaders::ShaderManifest const* Manifest = shaders::findBuiltinManifest(shaders::SceneUnlitShader);
        if (!Manifest || Manifest->MaterialSet == ~0u || Manifest->MaterialLayoutEntries.empty()) {
            return false;   // 着色器无材质集合(旧着色器; 几何管线退化为 2 集合)
        }
        rhi::BindGroupLayoutDescriptor Desc;
        Desc.Entries = Manifest->MaterialLayoutEntries;
        Desc.DebugName = "scene_material_set2";
        MaterialSet2Layout = Backend->device().createBindGroupLayout(Desc);
        if (!MaterialSet2Layout) {
            LOG_ERROR(LogSceneGraph, "材质集合布局(set2)创建失败");
            return false;
        }
        return true;
    }

    /** @brief 默认材质采样器(Linear + Repeat; 材质贴图通用)。 */
    bool ensureDefaultMaterialSampler()
    {
        if (DefaultMaterialSampler) {
            return true;
        }
        rhi::SamplerDescriptor Desc;
        Desc.MinFilter = rhi::EFilterMode::Linear;
        Desc.MagFilter = rhi::EFilterMode::Linear;
        Desc.MipFilter = rhi::EFilterMode::Linear;
        Desc.AddressU = rhi::ESamplerAddressMode::Repeat;
        Desc.AddressV = rhi::ESamplerAddressMode::Repeat;
        Desc.AddressW = rhi::ESamplerAddressMode::Repeat;
        Desc.MaxAnisotropy = 1.0f;
        Desc.DebugName = "scene_default_material_sampler";
        DefaultMaterialSampler = Backend->device().createSampler(Desc);
        return DefaultMaterialSampler != nullptr;
    }

    /** @brief 建 1×1 默认纹理(图像 + 视图 + 持久 staging, 挂起帧内上传);
     *         Dim=TextureCube 时层数 6(每层同色)。 */
    void queueDefaultTexture(std::shared_ptr<rhi::RImage>& Image,
                             std::shared_ptr<rhi::RImageView>& View,
                             uint8_t R, uint8_t G, uint8_t B, uint8_t A,
                             rhi::EImageDimension Dim = rhi::EImageDimension::Texture2D)
    {
        rhi::RDevice& Device = Backend->device();
        if (View) {
            return;   // 已就绪
        }
        uint32_t const Layers = (Dim == rhi::EImageDimension::Cube
                                 || Dim == rhi::EImageDimension::Texture2DArray) ? 6u : 1u;
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RGBA8_UNorm;
        Desc.Dimension = Dim;
        Desc.Width = 1;
        Desc.Height = 1;
        Desc.Depth = 1;
        Desc.MipLevels = 1;
        Desc.ArrayLayers = Layers;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled) | rhi::EImageUsage_t::TransferDst;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "scene_default_tex";
        Image = Device.createImage(Desc);
        View = Image ? Device.createImageView(rhi::ImageViewDescriptor{
                           Image, rhi::EFormat::RGBA8_UNorm, Dim,
                           rhi::EImageAspect::Color, 0, 1, 0, Layers})
                     : nullptr;
        if (!Image || !View) {
            LOG_ERROR(LogSceneGraph, "默认材质纹理创建失败");
            Image.reset();
            View.reset();
            return;
        }
        rhi::BufferDescriptor StagingDesc;
        StagingDesc.Size = static_cast<uint64_t>(Layers) * 4;
        StagingDesc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::TransferSrc);
        StagingDesc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
        StagingDesc.PersistentlyMapped = true;
        StagingDesc.DebugName = "scene_default_tex_staging";
        std::shared_ptr<rhi::RBuffer> Staging = Device.createBuffer(StagingDesc);
        if (!Staging) {
            LOG_ERROR(LogSceneGraph, "默认材质纹理 staging 创建失败");
            return;
        }
        void* Mapped = Staging->map(0, static_cast<uint64_t>(Layers) * 4);
        if (!Mapped) {
            LOG_ERROR(LogSceneGraph, "默认材质纹理 staging 映射失败");
            return;
        }
        auto* Pixels = static_cast<uint8_t*>(Mapped);
        for (uint32_t L = 0; L < Layers; ++L) {
            Pixels[L * 4 + 0] = R;
            Pixels[L * 4 + 1] = G;
            Pixels[L * 4 + 2] = B;
            Pixels[L * 4 + 3] = A;
        }
        Staging->unmap();
        PendingDefaultUploads.push_back(DefaultTexUpload{Image, Staging, 1, 1, Layers});
    }

    /** @brief 默认材质资源(白/法线/ORM 1×1 图 + 零值 UBO; 懒建)。 */
    bool ensureDefaultMaterialResources()
    {
        if (!ensureDefaultMaterialSampler()) {
            return false;
        }
        queueDefaultTexture(DefaultAlbedo, DefaultAlbedoView, 255, 255, 255, 255);
        queueDefaultTexture(DefaultNormal, DefaultNormalView, 128, 128, 255, 255);
        queueDefaultTexture(DefaultOrm, DefaultOrmView, 0, 255, 0, 255);
        if (!DefaultMaterialUbo) {
            rhi::BufferDescriptor Desc;
            Desc.Size = sizeof(SceneMaterialUniforms);
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "scene_default_material_ubo";
            DefaultMaterialUbo = Backend->device().createBuffer(Desc);
            if (!DefaultMaterialUbo) {
                LOG_ERROR(LogSceneGraph, "默认材质 UBO 创建失败");
                return false;
            }
            void* Mapped = DefaultMaterialUbo->map(0, sizeof(SceneMaterialUniforms));
            if (Mapped) {
                SceneMaterialUniforms U{};
                std::memcpy(Mapped, &U, sizeof(U));
                DefaultMaterialUbo->unmap();
            }
        }
        return DefaultAlbedoView && DefaultNormalView && DefaultOrmView && DefaultMaterialUbo;
    }

    /** @brief 默认材质绑定组(按清单材质集合布局泛化构建; 懒建)。 */
    std::shared_ptr<rhi::RBindGroup> ensureDefaultMaterialGroup()
    {
        if (DefaultMaterialGroup) {
            return DefaultMaterialGroup;
        }
        if (!ensureMaterialSet2Layout() || !ensureDefaultMaterialResources()) {
            return nullptr;
        }
        shaders::ShaderManifest const* Manifest = shaders::findBuiltinManifest(shaders::SceneUnlitShader);
        if (!Manifest) {
            return nullptr;
        }
        // 按清单材质集合条目逐 binding 填充(布局与清单一致, 绑定号来自反射
        // 真值 —— DXC 剔除未消费资源时布局收缩, 条目亦随之收缩, 不会
        // 绑定布局外的点)。
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = MaterialSet2Layout;
        for (rhi::BindGroupLayoutEntry const& Entry : Manifest->MaterialLayoutEntries) {
            if (Entry.Type == rhi::EDescriptorType::UniformBuffer) {
                Desc.Entries.push_back(rhi::BindGroupEntry{
                    Entry.Binding, 0,
                    rhi::BufferBinding{DefaultMaterialUbo, 0, sizeof(SceneMaterialUniforms)}});
            } else if (Entry.Type == rhi::EDescriptorType::CombinedImageSampler) {
                std::shared_ptr<rhi::RImageView> View = DefaultAlbedoView;
                if (Entry.Binding == SceneNormalBinding) {
                    View = DefaultNormalView;
                } else if (Entry.Binding == SceneOrmBinding) {
                    View = DefaultOrmView;
                }
                if (!View) {
                    LOG_ERROR(LogSceneGraph, "默认材质纹理视图缺失(binding {})", Entry.Binding);
                    return nullptr;
                }
                Desc.Entries.push_back(rhi::BindGroupEntry{
                    Entry.Binding, 0,
                    rhi::CombinedImageSamplerBinding{View, DefaultMaterialSampler}});
            }
        }
        Desc.DebugName = "scene_default_material";
        DefaultMaterialGroup = Backend->device().createBindGroup(Desc);
        if (!DefaultMaterialGroup) {
            LOG_ERROR(LogSceneGraph, "默认材质绑定组创建失败");
        }
        return DefaultMaterialGroup;
    }


    // ========================================================================
    // #9 IBL: 环境立方图 + BRDF LUT(启动帧 compute 生成)
    // ========================================================================

    bool ensureIblSampler()
    {
        if (IblSampler) {
            return true;
        }
        rhi::SamplerDescriptor Desc;
        Desc.MinFilter = rhi::EFilterMode::Linear;
        Desc.MagFilter = rhi::EFilterMode::Linear;
        Desc.MipFilter = rhi::EFilterMode::Linear;
        Desc.AddressU = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.AddressV = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.AddressW = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.MaxAnisotropy = 1.0f;
        Desc.DebugName = "scene_ibl_sampler";
        IblSampler = Backend->device().createSampler(Desc);
        return IblSampler != nullptr;
    }

    bool ensureIblLayouts()
    {
        if (IblComputeLayout && IblComputePipelineLayout) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();
        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
            0,
            rhi::EDescriptorType::StorageImage,
            1,
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
            {},
        });
        BglDesc.DebugName = "ibl_compute_set0";
        IblComputeLayout = Device.createBindGroupLayout(BglDesc);
        if (!IblComputeLayout) {
            LOG_ERROR(LogSceneGraph, "IBL compute 布局创建失败");
            return false;
        }
        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {IblComputeLayout};
        LayoutDesc.PushConstantRanges.push_back(rhi::PushConstantRange{
            infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
            0,
            32,   // uint4 + float4(env 生成参数)
        });
        LayoutDesc.DebugName = "ibl_compute_pipeline_layout";
        IblComputePipelineLayout = Device.createPipelineLayout(LayoutDesc);
        if (!IblComputePipelineLayout) {
            LOG_ERROR(LogSceneGraph, "IBL compute 管线布局创建失败");
            return false;
        }
        return true;
    }

    /** @brief BRDF LUT 资源(256×256 RG16F; 懒建 + 挂起启动帧生成)。 */
    void ensureBrdfLutResources()
    {
        if (BrdfLutView) {
            return;
        }
        rhi::RDevice& Device = Backend->device();
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RG16_Float;
        Desc.Dimension = rhi::EImageDimension::Texture2D;
        Desc.Width = 256;
        Desc.Height = 256;
        Desc.Depth = 1;
        Desc.MipLevels = 1;
        Desc.ArrayLayers = 1;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
            | rhi::EImageUsage_t::Storage;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "scene_brdf_lut";
        BrdfLutImage = Device.createImage(Desc);
        BrdfLutView = BrdfLutImage ? Device.createImageView(rhi::ImageViewDescriptor{
                                         BrdfLutImage, rhi::EFormat::RG16_Float,
                                         rhi::EImageDimension::Texture2D, rhi::EImageAspect::Color,
                                         0, 1, 0, 1})
                                   : nullptr;
        if (!BrdfLutImage || !BrdfLutView) {
            LOG_ERROR(LogSceneGraph, "BRDF LUT 创建失败");
            BrdfLutImage.reset();
            BrdfLutView.reset();
            return;
        }
        BrdfLutPending = true;
    }

    /** @brief 环境立方图资源(64×64×6 RGBA16F, 4 mips; 懒建 + 挂起启动帧生成)。 */
    void ensureEnvResources(scene::RenderScene const& Scene)
    {
        if (EnvCubeView) {
            return;
        }
        // 太阳方向/强度(大气参数; #8 大气散射落地后由 Sky LUT 接管)。
        infra::Vec3f Sun = Scene.atmosphere().SunDirection.normalized(infra::Vec3f{0.3f, 1.0f, 0.2f});
        EnvSunDir = {Sun.x(), Sun.y(), Sun.z()};
        EnvSunIntensity = 4.0f;

        rhi::RDevice& Device = Backend->device();
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RGBA16_Float;
        Desc.Dimension = rhi::EImageDimension::Texture2DArray;
        Desc.Width = 64;
        Desc.Height = 64;
        Desc.Depth = 1;
        Desc.MipLevels = 4;
        Desc.ArrayLayers = 6;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
            | rhi::EImageUsage_t::Storage
            | rhi::EImageUsage_t::TransferSrc | rhi::EImageUsage_t::TransferDst;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "scene_env_cube";
        EnvCubeImage = Device.createImage(Desc);
        // compute 写视图仅 mip 0(imageStore 只能写视图基础 mip; 其余 mip 经
        // 帧内 blit 降采样生成); 采样视图含全部 mip。
        EnvCubeView = EnvCubeImage ? Device.createImageView(rhi::ImageViewDescriptor{
                                         EnvCubeImage, rhi::EFormat::RGBA16_Float,
                                         rhi::EImageDimension::Texture2DArray, rhi::EImageAspect::Color,
                                         0, 1, 0, 6})
                                   : nullptr;
        EnvSampleView = EnvCubeImage ? Device.createImageView(rhi::ImageViewDescriptor{
                                           EnvCubeImage, rhi::EFormat::RGBA16_Float,
                                           rhi::EImageDimension::Texture2DArray, rhi::EImageAspect::Color,
                                           0, 4, 0, 6})
                                     : nullptr;
        if (!EnvCubeImage || !EnvCubeView || !EnvSampleView) {
            LOG_ERROR(LogSceneGraph, "环境立方图创建失败");
            EnvCubeImage.reset();
            EnvCubeView.reset();
            EnvSampleView.reset();
            return;
        }
        EnvPending = true;
    }

    /** @brief IBL 兜底资源(1×1 黑立方图 + 黑 LUT; 生成前绑定, 贡献为 0)。 */
    void ensureIblDefaults()
    {
        queueDefaultTexture(DefaultEnvCube, DefaultEnvCubeView, 0, 0, 0, 255,
                            rhi::EImageDimension::Texture2DArray);
        queueDefaultTexture(DefaultLut, DefaultLutView, 0, 0, 0, 255);
    }

    /** @brief 环境/BRDF compute 绑定组(每资源一张; 懒建)。 */
    std::shared_ptr<rhi::RBindGroup> ensureIblComputeGroup(std::shared_ptr<rhi::RImageView> const& View)
    {
        if (!ensureIblLayouts() || !View) {
            return nullptr;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = IblComputeLayout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::StorageTextureBinding{View}});
        Desc.DebugName = "ibl_compute_bindgroup";
        return Backend->device().createBindGroup(Desc);
    }

    // ========================================================================
    // #10 后处理: SSAO + TAA
    // ========================================================================

    bool ensureDepthSampler()
    {
        if (DepthSampler) {
            return true;
        }
        rhi::SamplerDescriptor Desc;
        Desc.MinFilter = rhi::EFilterMode::Nearest;
        Desc.MagFilter = rhi::EFilterMode::Nearest;
        Desc.MipFilter = rhi::EFilterMode::Nearest;
        Desc.AddressU = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.AddressV = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.AddressW = rhi::ESamplerAddressMode::ClampToEdge;
        Desc.MaxAnisotropy = 1.0f;
        Desc.DebugName = "scene_depth_sampler";
        DepthSampler = Backend->device().createSampler(Desc);
        return DepthSampler != nullptr;
    }

    bool ensureSsaoLayouts()
    {
        if (SsaoLayout && SsaoPipelineLayout && SsaoPipeline) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();
        if (!SsaoLayout) {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0, rhi::EDescriptorType::UniformBuffer, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                1, rhi::EDescriptorType::CombinedImageSampler, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                2, rhi::EDescriptorType::StorageImage, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.DebugName = "ssao_set0";
            SsaoLayout = Device.createBindGroupLayout(BglDesc);
            if (!SsaoLayout) {
                LOG_ERROR(LogSceneGraph, "SSAO 布局创建失败");
                return false;
            }
            rhi::PipelineLayoutDescriptor LayoutDesc;
            LayoutDesc.BindGroupLayouts = {SsaoLayout};
            LayoutDesc.DebugName = "ssao_pipeline_layout";
            SsaoPipelineLayout = Device.createPipelineLayout(LayoutDesc);
            if (!SsaoPipelineLayout) {
                LOG_ERROR(LogSceneGraph, "SSAO 管线布局创建失败");
                return false;
            }
        }
        if (!SsaoPipeline) {
            auto Cs = Backend->shaders().get(Device, shaders::SsaoShader, rhi::EShaderStage_t::Compute);
            if (!Cs) {
                return false;
            }
            rhi::ComputePipelineDescriptor Desc;
            Desc.Layout = SsaoPipelineLayout;
            Desc.Compute = {Cs, {}};
            Desc.DebugName = "ssao_pipeline";
            SsaoPipeline = Device.createComputePipeline(Desc);
        }
        return SsaoPipeline != nullptr;
    }

    bool ensureSsaoBlurLayouts()
    {
        if (SsaoBlurLayout && SsaoBlurPipelineLayout && SsaoBlurPipeline) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();
        if (!SsaoBlurLayout) {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0, rhi::EDescriptorType::StorageImage, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                1, rhi::EDescriptorType::StorageImage, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.DebugName = "ssao_blur_set0";
            SsaoBlurLayout = Device.createBindGroupLayout(BglDesc);
            if (!SsaoBlurLayout) {
                LOG_ERROR(LogSceneGraph, "SSAO blur 布局创建失败");
                return false;
            }
            rhi::PipelineLayoutDescriptor LayoutDesc;
            LayoutDesc.BindGroupLayouts = {SsaoBlurLayout};
            LayoutDesc.DebugName = "ssao_blur_pipeline_layout";
            SsaoBlurPipelineLayout = Device.createPipelineLayout(LayoutDesc);
            if (!SsaoBlurPipelineLayout) {
                LOG_ERROR(LogSceneGraph, "SSAO blur 管线布局创建失败");
                return false;
            }
        }
        if (!SsaoBlurPipeline) {
            auto Cs = Backend->shaders().get(Device, shaders::SsaoBlurShader, rhi::EShaderStage_t::Compute);
            if (!Cs) {
                return false;
            }
            rhi::ComputePipelineDescriptor Desc;
            Desc.Layout = SsaoBlurPipelineLayout;
            Desc.Compute = {Cs, {}};
            Desc.DebugName = "ssao_blur_pipeline";
            SsaoBlurPipeline = Device.createComputePipeline(Desc);
        }
        return SsaoBlurPipeline != nullptr;
    }

    bool ensureTaaLayouts()
    {
        if (TaaLayout && TaaPipelineLayout && TaaPipeline) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();
        if (!TaaLayout) {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0, rhi::EDescriptorType::UniformBuffer, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            for (uint32_t B : {1u, 2u, 3u}) {
                BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                    B, rhi::EDescriptorType::CombinedImageSampler, 1,
                    infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            }
            for (uint32_t B : {4u, 5u}) {
                BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                    B, rhi::EDescriptorType::StorageImage, 1,
                    infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            }
            BglDesc.DebugName = "taa_set0";
            TaaLayout = Device.createBindGroupLayout(BglDesc);
            if (!TaaLayout) {
                LOG_ERROR(LogSceneGraph, "TAA 布局创建失败");
                return false;
            }
            rhi::PipelineLayoutDescriptor LayoutDesc;
            LayoutDesc.BindGroupLayouts = {TaaLayout};
            LayoutDesc.DebugName = "taa_pipeline_layout";
            TaaPipelineLayout = Device.createPipelineLayout(LayoutDesc);
            if (!TaaPipelineLayout) {
                LOG_ERROR(LogSceneGraph, "TAA 管线布局创建失败");
                return false;
            }
        }
        if (!TaaPipeline) {
            auto Cs = Backend->shaders().get(Device, shaders::TaaShader, rhi::EShaderStage_t::Compute);
            if (!Cs) {
                return false;
            }
            rhi::ComputePipelineDescriptor Desc;
            Desc.Layout = TaaPipelineLayout;
            Desc.Compute = {Cs, {}};
            Desc.DebugName = "taa_pipeline";
            TaaPipeline = Device.createComputePipeline(Desc);
        }
        return TaaPipeline != nullptr;
    }

    /** @brief SSAO 设备纹理(R16F 半分辨率 × 2; 尺寸变化重建; 手工屏障)。 */
    void ensureSsaoDeviceResources(uint32_t Width, uint32_t Height)
    {
        uint32_t const HalfW = std::max(1u, Width / 2);
        uint32_t const HalfH = std::max(1u, Height / 2);
        if (SsaoView && SsaoBlurView && SsaoWidth == HalfW && SsaoHeight == HalfH) {
            return;
        }
        rhi::RDevice& Device = Backend->device();
        SsaoImage.reset();
        SsaoView.reset();
        SsaoBlurImage.reset();
        SsaoBlurView.reset();
        for (int I = 0; I < 2; ++I) {
            rhi::ImageDescriptor Desc;
            Desc.Format = rhi::EFormat::R16_Float;
            Desc.Dimension = rhi::EImageDimension::Texture2D;
            Desc.Width = HalfW;
            Desc.Height = HalfH;
            Desc.Depth = 1;
            Desc.MipLevels = 1;
            Desc.ArrayLayers = 1;
            Desc.Samples = rhi::ESampleCount::Count1;
            Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
                | rhi::EImageUsage_t::Storage;
            Desc.SharingMode = rhi::ESharingMode::Exclusive;
            Desc.Tiling = rhi::EImageTiling::Optimal;
            Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
            Desc.DebugName = I == 0 ? "ssao" : "ssao_blur";
            std::shared_ptr<rhi::RImage> Img = Device.createImage(Desc);
            std::shared_ptr<rhi::RImageView> View =
                Img ? Device.createImageView(rhi::ImageViewDescriptor{
                          Img, rhi::EFormat::R16_Float, rhi::EImageDimension::Texture2D,
                          rhi::EImageAspect::Color, 0, 1, 0, 1})
                    : nullptr;
            if (!Img || !View) {
                LOG_ERROR(LogSceneGraph, "SSAO 设备纹理创建失败({})", I);
                SsaoImage.reset();
                SsaoView.reset();
                SsaoBlurImage.reset();
                SsaoBlurView.reset();
                SsaoWidth = 0;
                SsaoHeight = 0;
                return;
            }
            if (I == 0) {
                SsaoImage = Img;
                SsaoView = View;
            } else {
                SsaoBlurImage = Img;
                SsaoBlurView = View;
            }
        }
        SsaoWidth = HalfW;
        SsaoHeight = HalfH;
    }

    /** @brief TAA 输出设备纹理(RGBA16F 全分辨率; 尺寸变化重建)。 */
    void ensureTaaOutputDevice(uint32_t Width, uint32_t Height)
    {
        if (TaaOutputView && TaaOutputWidth == Width && TaaOutputHeight == Height) {
            return;
        }
        rhi::RDevice& Device = Backend->device();
        TaaOutputImage.reset();
        TaaOutputView.reset();
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RGBA16_Float;
        Desc.Dimension = rhi::EImageDimension::Texture2D;
        Desc.Width = Width;
        Desc.Height = Height;
        Desc.Depth = 1;
        Desc.MipLevels = 1;
        Desc.ArrayLayers = 1;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
            | rhi::EImageUsage_t::Storage;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "taa_output";
        TaaOutputImage = Device.createImage(Desc);
        TaaOutputView = TaaOutputImage
                            ? Device.createImageView(rhi::ImageViewDescriptor{
                                  TaaOutputImage, rhi::EFormat::RGBA16_Float,
                                  rhi::EImageDimension::Texture2D, rhi::EImageAspect::Color,
                                  0, 1, 0, 1})
                            : nullptr;
        if (!TaaOutputImage || !TaaOutputView) {
            LOG_ERROR(LogSceneGraph, "TAA 输出纹理创建失败");
            TaaOutputImage.reset();
            TaaOutputView.reset();
            return;
        }
        TaaOutputWidth = Width;
        TaaOutputHeight = Height;
    }

    /** @brief #12 SSR 设备输出纹理(全分辨率 RGBA16F; 尺寸变化重建)。 */
    void ensureSsrDeviceResources(uint32_t Width, uint32_t Height)
    {
        if (SsrView && SsrWidth == Width && SsrHeight == Height) {
            return;
        }
        rhi::RDevice& Device = Backend->device();
        SsrImage.reset();
        SsrView.reset();
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RGBA16_Float;
        Desc.Dimension = rhi::EImageDimension::Texture2D;
        Desc.Width = Width;
        Desc.Height = Height;
        Desc.Depth = 1;
        Desc.MipLevels = 1;
        Desc.ArrayLayers = 1;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
            | rhi::EImageUsage_t::Storage;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "ssr";
        SsrImage = Device.createImage(Desc);
        SsrView = SsrImage ? Device.createImageView(rhi::ImageViewDescriptor{
                                 SsrImage, rhi::EFormat::RGBA16_Float,
                                 rhi::EImageDimension::Texture2D, rhi::EImageAspect::Color,
                                 0, 1, 0, 1})
                           : nullptr;
        if (!SsrImage || !SsrView) {
            LOG_ERROR(LogSceneGraph, "SSR 纹理创建失败");
            SsrImage.reset();
            SsrView.reset();
            return;
        }
        SsrWidth = Width;
        SsrHeight = Height;
    }

    bool ensureSsrLayouts()
    {
        if (SsrLayout && SsrPipelineLayout && SsrPipeline) {
            return true;
        }
        rhi::RDevice& Device = Backend->device();
        if (!SsrLayout) {
            rhi::BindGroupLayoutDescriptor BglDesc;
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                0, rhi::EDescriptorType::UniformBuffer, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            for (uint32_t B : {1u, 2u}) {
                BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                    B, rhi::EDescriptorType::CombinedImageSampler, 1,
                    infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            }
            BglDesc.Entries.push_back(rhi::BindGroupLayoutEntry{
                3, rhi::EDescriptorType::StorageImage, 1,
                infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute), {}});
            BglDesc.DebugName = "ssr_set0";
            SsrLayout = Device.createBindGroupLayout(BglDesc);
            if (!SsrLayout) {
                LOG_ERROR(LogSceneGraph, "SSR 布局创建失败");
                return false;
            }
            rhi::PipelineLayoutDescriptor LayoutDesc;
            LayoutDesc.BindGroupLayouts = {SsrLayout};
            LayoutDesc.DebugName = "ssr_pipeline_layout";
            SsrPipelineLayout = Device.createPipelineLayout(LayoutDesc);
            if (!SsrPipelineLayout) {
                LOG_ERROR(LogSceneGraph, "SSR 管线布局创建失败");
                return false;
            }
        }
        if (!SsrPipeline) {
            auto Cs = Backend->shaders().get(Device, shaders::SsrShader, rhi::EShaderStage_t::Compute);
            if (!Cs) {
                return false;
            }
            rhi::ComputePipelineDescriptor Desc;
            Desc.Layout = SsrPipelineLayout;
            Desc.Compute = {Cs, {}};
            Desc.DebugName = "ssr_pipeline";
            SsrPipeline = Device.createComputePipeline(Desc);
        }
        return SsrPipeline != nullptr;
    }

    /** @brief TAA 历史 ping-pong(设备级; 尺寸变化时重建; 懒建)。 */
    void ensureTaaHistory(uint32_t Width, uint32_t Height)
    {
        if (TaaHistoryViews[0] && TaaHistoryViews[1]) {
            return;
        }
        rhi::RDevice& Device = Backend->device();
        for (uint32_t I = 0; I < 2; ++I) {
            rhi::ImageDescriptor Desc;
            Desc.Format = rhi::EFormat::RGBA16_Float;
            Desc.Dimension = rhi::EImageDimension::Texture2D;
            Desc.Width = Width;
            Desc.Height = Height;
            Desc.Depth = 1;
            Desc.MipLevels = 1;
            Desc.ArrayLayers = 1;
            Desc.Samples = rhi::ESampleCount::Count1;
            Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
                | rhi::EImageUsage_t::Storage;
            Desc.SharingMode = rhi::ESharingMode::Exclusive;
            Desc.Tiling = rhi::EImageTiling::Optimal;
            Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
            Desc.DebugName = "taa_history";
            TaaHistoryImages[I] = Device.createImage(Desc);
            TaaHistoryViews[I] = TaaHistoryImages[I]
                                     ? Device.createImageView(rhi::ImageViewDescriptor{
                                           TaaHistoryImages[I], rhi::EFormat::RGBA16_Float,
                                           rhi::EImageDimension::Texture2D, rhi::EImageAspect::Color,
                                           0, 1, 0, 1})
                                     : nullptr;
            TaaHistoryValid[I] = false;   // 首帧内容未定义
            if (!TaaHistoryViews[I]) {
                LOG_ERROR(LogSceneGraph, "TAA 历史纹理创建失败({})", I);
                return;
            }
        }
    }


    // ---- 白图/默认纹理/IBL 启动帧上传 pass(声明期在 Passes 首位; 仅挂起时存在) ----
    void declareWhiteUpload(ScenePassDeclare& D)
    {
        if (!WhiteUploadPending && PendingDefaultUploads.empty() && !BrdfLutPending && !EnvPending) {
            return;
        }
        // 评审修复(2026-12-24): 显式 RDG 依赖 —— 对同步 token 缓冲声明
        // write(CopyDst), 采样白图的 geometry pass 声明 read(CopyDst),
        // 使"上传先于采样"成为编译期拓扑依赖边, 不再依赖"无访问 pass 豁免"
        // (rdg/RDG.cpp cullPasses)+ 声明序 + Kahn 稳定序的隐式约定。回调
        // 无需触碰该缓冲(执行器自动插入的缓冲屏障为无害空屏障)。
        if (Build.WhiteUploadSync.isValid()) {
            D.Graph.write(Build.WhiteUploadSync, rdg::ERdgState::CopyDst);
        }
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addCopyPass(
            "shadow_white_upload", [this](rdg::PassContext& Ctx) { recordWhiteUpload(Ctx); });
    }

    void recordWhiteUpload(rdg::PassContext& Ctx)
    {
        rhi::RCommandList& CommandList = Ctx.CommandList;

        // ---- 阴影白图(独立门控; 评审修复: 原早退按 WhiteUploadPending 门控
        //      整函数, 阴影禁用时默认纹理/IBL 生成被一并跳过) ----
        if (WhiteUploadPending && ShadowWhiteStaging && ShadowWhiteImage) {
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
        // ---- H9 材质接线: 挂起的默认材质纹理(白/法线/ORM 1×1)同帧上传 ----
        for (DefaultTexUpload& Up : PendingDefaultUploads) {
            rhi::ImageBarrier ToCopy{
                Up.Image,
                rhi::EResourceState::Undefined,
                rhi::EResourceState::CopyDst,
                {rhi::EImageAspect::Color, 0, 1, 0, Up.LayerCount},
                std::nullopt,
                std::nullopt,
            };
            CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToCopy, 1));
            for (uint32_t L = 0; L < Up.LayerCount; ++L) {
                rhi::BufferImageCopyRegion TexRegion;
                TexRegion.BufferOffset = static_cast<uint64_t>(L) * 4;
                TexRegion.BufferRowLength = 0;
                TexRegion.BufferImageHeight = 0;
                TexRegion.Image = {rhi::EImageAspect::Color, 0, 1, L, 1};
                TexRegion.ImageOffset = {0, 0, 0};
                TexRegion.ImageExtent = {Up.Width, Up.Height, 1};
                CommandList.copyBufferToImage(Up.Staging, Up.Image,
                                              std::span<rhi::BufferImageCopyRegion const>(&TexRegion, 1));
            }
            rhi::ImageBarrier ToSample{
                Up.Image,
                rhi::EResourceState::CopyDst,
                rhi::EResourceState::ShaderReadOnly,
                {rhi::EImageAspect::Color, 0, 1, 0, Up.LayerCount},
                std::nullopt,
                std::nullopt,
            };
            CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToSample, 1));
        }
        PendingDefaultUploads.clear();   // 录制完毕(随本帧提交统一执行)

        // ---- #9 IBL 启动帧生成: BRDF LUT(256×256 RG16F) ----
        if (BrdfLutPending && BrdfLutImage && BrdfLutView && ensureIblLayouts()) {
            auto Cs = Backend->shaders().get(Backend->device(), shaders::BrdfLutShader,
                                             rhi::EShaderStage_t::Compute);
            if (Cs && !BrdfLutPipeline) {
                rhi::ComputePipelineDescriptor Desc;
                Desc.Layout = IblComputePipelineLayout;
                Desc.Compute = {Cs, {}};
                Desc.DebugName = "brdf_lut_pipeline";
                BrdfLutPipeline = Backend->device().createComputePipeline(Desc);
            }
            if (BrdfLutPipeline && !BrdfLutComputeGroup) {
                BrdfLutComputeGroup = ensureIblComputeGroup(BrdfLutView);
            }
            if (BrdfLutPipeline && BrdfLutComputeGroup) {
                rhi::ImageBarrier ToWrite{BrdfLutImage, rhi::EResourceState::Undefined,
                                          rhi::EResourceState::ShaderStorage,
                                          {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                          std::nullopt, std::nullopt};
                CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));
                CommandList.bindPipeline(BrdfLutPipeline);
                std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{BrdfLutComputeGroup};
                CommandList.bindBindGroups(IblComputePipelineLayout, 0, Groups);
                CommandList.dispatch(256 / 8, 256 / 8, 1);
                rhi::ImageBarrier ToRead{BrdfLutImage, rhi::EResourceState::ShaderStorage,
                                         rhi::EResourceState::ShaderReadOnly,
                                         {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                         std::nullopt, std::nullopt};
                CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
                BrdfLutPending = false;
            }
        }

        // ---- #9 IBL 启动帧生成: 程序化环境立方图(6 面 × 4 mips) ----
        if (EnvPending && EnvCubeImage && EnvCubeView && ensureIblLayouts()) {
            auto Cs = Backend->shaders().get(Backend->device(), shaders::EnvCubemapShader,
                                             rhi::EShaderStage_t::Compute);
            if (Cs && !EnvCubemapPipeline) {
                rhi::ComputePipelineDescriptor Desc;
                Desc.Layout = IblComputePipelineLayout;
                Desc.Compute = {Cs, {}};
                Desc.DebugName = "env_cubemap_pipeline";
                EnvCubemapPipeline = Backend->device().createComputePipeline(Desc);
            }
            if (EnvCubemapPipeline && !EnvComputeGroup) {
                EnvComputeGroup = ensureIblComputeGroup(EnvCubeView);
            }
            if (EnvCubemapPipeline && EnvComputeGroup) {
                rhi::ImageBarrier ToWrite{EnvCubeImage, rhi::EResourceState::Undefined,
                                          rhi::EResourceState::ShaderStorage,
                                          {rhi::EImageAspect::Color, 0, 1, 0, 6},
                                          std::nullopt, std::nullopt};
                CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));
                CommandList.bindPipeline(EnvCubemapPipeline);
                std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{EnvComputeGroup};
                CommandList.bindBindGroups(IblComputePipelineLayout, 0, Groups);
                // imageStore 只能写视图基础 mip → compute 仅生成 mip 0, 其余
                // mip 经 blit 降采样(同一图像内 blit 需 GENERAL 布局)。
                for (uint32_t Face = 0; Face < 6; ++Face) {
                    struct EnvPushC {
                        uint32_t Params[4];     // face, mip, 0, 0
                        std::array<float, 4> Sun;
                    };
                    EnvPushC const Push{{Face, 0u, 0, 0},
                                        {EnvSunDir[0], EnvSunDir[1], EnvSunDir[2],
                                         EnvSunIntensity}};
                    CommandList.pushConstants(IblComputePipelineLayout,
                                  infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Compute),
                                  0,
                                  std::span<std::byte const>{
                                      reinterpret_cast<std::byte const*>(&Push), sizeof(Push)});
                    CommandList.dispatch((64 + 7) / 8, (64 + 7) / 8, 1);
                }
                // mip N → N+1 降采样。RHI 的 blitImage 固定按
                // TRANSFER_SRC/TRANSFER_DST 布局访问(见 VulkanCommandList::
                // blitImage), 因此这里必须逐 mip 做 CopySrc/CopyDst 转换 ——
                // 不能像旧实现那样整体切到 GENERAL(校验层会报
                // vkCmdBlitImage srcImageLayout 不匹配 + 下一 mip 仍是 UNDEFINED)。
                // 逐个 mip 状态:
                //   mip0: compute 写完在 GENERAL(ShaderStorage)
                //   mip1..3: 先 Undefined→CopyDst 再被 blit 写
                rhi::ImageBarrier ToSrc{EnvCubeImage, rhi::EResourceState::ShaderStorage,
                                        rhi::EResourceState::CopySrc,
                                        {rhi::EImageAspect::Color, 0, 1, 0, 6},
                                        std::nullopt, std::nullopt};
                CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToSrc, 1));
                for (uint32_t Mip = 0; Mip + 1 < 4; ++Mip) {
                    // 目标 mip: Undefined → CopyDst(内容由本次 blit 写入)。
                    rhi::ImageBarrier DstInit{EnvCubeImage, rhi::EResourceState::Undefined,
                                              rhi::EResourceState::CopyDst,
                                              {rhi::EImageAspect::Color, Mip + 1, 1, 0, 6},
                                              std::nullopt, std::nullopt};
                    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&DstInit, 1));
                    uint32_t const SrcW = 64u >> Mip;
                    uint32_t const DstW = SrcW / 2;
                    rhi::ImageBlitRegion Region;
                    Region.Source = {rhi::EImageAspect::Color, Mip, 1, 0, 6};
                    Region.Destination = {rhi::EImageAspect::Color, Mip + 1, 1, 0, 6};
                    Region.SourceOffsets = {rhi::ImageOffset3D{0, 0, 0},
                                            rhi::ImageOffset3D{static_cast<int32_t>(SrcW),
                                                               static_cast<int32_t>(SrcW), 1}};
                    Region.DestinationOffsets = {rhi::ImageOffset3D{0, 0, 0},
                                                 rhi::ImageOffset3D{static_cast<int32_t>(DstW),
                                                                    static_cast<int32_t>(DstW), 1}};
                    CommandList.blitImage(EnvCubeImage, EnvCubeImage,
                                          std::span<rhi::ImageBlitRegion const>(&Region, 1),
                                          rhi::EFilterMode::Linear);
                    // 被写的 mip 成为下一个 mip 的 CopySrc 源(最后一个 mip 不进
                    // 此转换, 最终由 ToRead 收尾)。
                    if (Mip + 2 < 4) {
                        rhi::ImageBarrier DstToSrc{EnvCubeImage, rhi::EResourceState::CopyDst,
                                                   rhi::EResourceState::CopySrc,
                                                   {rhi::EImageAspect::Color, Mip + 1, 1, 0, 6},
                                                   std::nullopt, std::nullopt};
                        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&DstToSrc, 1));
                    }
                }
                // 收尾: mip0..2 处于 CopySrc, mip3 处于 CopyDst → 采样读态。
                for (uint32_t Mip = 0; Mip < 3; ++Mip) {
                    rhi::ImageBarrier ToRead{EnvCubeImage, rhi::EResourceState::CopySrc,
                                             rhi::EResourceState::ShaderReadOnly,
                                             {rhi::EImageAspect::Color, Mip, 1, 0, 6},
                                             std::nullopt, std::nullopt};
                    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
                }
                {
                    rhi::ImageBarrier ToRead{EnvCubeImage, rhi::EResourceState::CopyDst,
                                             rhi::EResourceState::ShaderReadOnly,
                                             {rhi::EImageAspect::Color, 3, 1, 0, 6},
                                             std::nullopt, std::nullopt};
                    CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
                }
                EnvPending = false;
            }
        }
    }

    // ========================================================================
    // Bloom 绑定组(执行期视图; 每帧缓存, build 清零)
    // ========================================================================

    std::shared_ptr<rhi::RBindGroup> ensureBloomBindGroup(std::shared_ptr<rhi::RImageView> const& V0,
                                                          std::shared_ptr<rhi::RImageView> const& V1,
                                                          std::shared_ptr<rhi::RImageView> const& Ao,
                                                          std::shared_ptr<rhi::RImageView> const& DepthV,
                                                          std::shared_ptr<rhi::RBuffer> const& FrameBuf,
                                                          std::shared_ptr<rhi::RImageView> const& SsrV)
    {
        if (!ensureBloomLayout() || !V0 || !Ao || !DepthV || !FrameBuf || !SsrV || !ensureBloomLinearSampler()
            || !ensureDepthSampler()) {
            return nullptr;
        }
        uintptr_t const K0 = reinterpret_cast<uintptr_t>(V0.get());
        uintptr_t const K1 = V1 ? reinterpret_cast<uintptr_t>(V1.get()) : K0;
        uintptr_t const KA = reinterpret_cast<uintptr_t>(Ao.get());
        uintptr_t const KD = reinterpret_cast<uintptr_t>(DepthV.get());
        uintptr_t const KF = reinterpret_cast<uintptr_t>(FrameBuf.get());
        uintptr_t const KS = reinterpret_cast<uintptr_t>(SsrV.get());
        for (auto const& [Key, Group] : BloomBindGroups) {
            if (std::get<0>(Key) == K0 && std::get<1>(Key) == K1 && std::get<2>(Key) == KA
                && std::get<3>(Key) == KD && std::get<4>(Key) == KF && std::get<5>(Key) == KS) {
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
        Desc.Entries.push_back(rhi::BindGroupEntry{
            2, 0, rhi::CombinedImageSamplerBinding{Ao, BloomLinearSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            3, 0, rhi::CombinedImageSamplerBinding{DepthV, DepthSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            4, 0, rhi::BufferBinding{FrameBuf, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{
            5, 0, rhi::CombinedImageSamplerBinding{SsrV, BloomLinearSampler}});
        Desc.DebugName = "bloom_bindgroup";
        auto Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            LOG_ERROR(LogSceneGraph, "Bloom bind group 创建失败");
            return nullptr;
        }
        BloomBindGroups.emplace_back(std::make_tuple(K0, K1, KA, KD, KF, KS), Group);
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
        // W4 多视图参数化: 相机取自 FrameView(SceneCapture/3DView 子图传入
        // 自己的相机; 主帧路径 View.Camera = Scene.camera(), 行为不变)。
        scene::CameraComponent const& Camera = View.Camera;
        infra::Mat4f const ViewProjBase = Camera.viewProj(Aspect);
        // #10 TAA: Halton(2,3) 抖动 → 裁剪空间平移(TAA 关闭时抖动为 0)。
        auto Halton = [](uint32_t Index, uint32_t Base) {
            float F = 1.0f, R = 0.0f;
            uint32_t I = Index;
            while (I > 0) {
                F /= static_cast<float>(Base);
                R += F * static_cast<float>(I % Base);
                I /= Base;
            }
            return R;
        };
        float Jx = 0.0f, Jy = 0.0f;
        if (Build.TaaEnabled && View.Width > 0 && View.Height > 0) {
            Jx = (Halton(View.FrameIndex + 1, 2) * 2.0f - 1.0f) / static_cast<float>(View.Width);
            Jy = (Halton(View.FrameIndex + 1, 3) * 2.0f - 1.0f) / static_cast<float>(View.Height);
        }
        // T = 裁剪空间平移(NDC 偏移); 列主序: col3 = (Jx, Jy, 0, 1)。
        infra::Mat4f JitterMat = infra::Mat4f::identity();
        JitterMat[3][0] = Jx;
        JitterMat[3][1] = Jy;
        infra::Mat4f const ViewProj = JitterMat * ViewProjBase;
        storeMat4ColumnMajor(ViewProj, U.ViewProj);
        storeMat4ColumnMajor(ViewProj.inverse(), U.InvViewProj);

        U.CameraPos = {Camera.Position.x(), Camera.Position.y(),
                       Camera.Position.z(), 1.0f};
        U.ViewParams = {Camera.Near, Camera.Far,
                        static_cast<float>(View.Width), static_cast<float>(View.Height)};
        // W6-1 时间通道: FrameParams.y = 游戏线程传入的累计时间(太阳等动画
        // 时间源; 未接入时钟的路径传 0, 以帧号作单调代理)。
        U.FrameParams = {static_cast<float>(View.FrameIndex),
                         View.TimeSeconds > 0.0f ? View.TimeSeconds
                                                 : static_cast<float>(View.FrameIndex),
                         Build.ShadowEnabled ? 1.0f : 0.0f,
                         static_cast<float>(Build.ShadowMapSize)};   // w = 阴影图分辨率(PCF 步进)
        // W6-1 时间系统: 环境光取自场景(游戏层按太阳高度驱动昼夜亮度);
        // 无场景数据时保持旧硬编码默认。
        if (Build.Scene) {
            infra::LinearColor3D const AmbientColor = Build.Scene->ambient();
            U.Ambient = {AmbientColor.r(), AmbientColor.g(), AmbientColor.b(), 0.0f};
        } else {
            U.Ambient = {0.15f, 0.15f, 0.18f, 0.0f};
        }
        // ---- W6: 后处理数值级参数(每帧快照 → 帧 UBO PostProcess 段) ----
        // 开关级(Settings.Post)变化经 setSettings/bump 使版本失效并重编 RDG;
        // 数值级(Settings.PostProcess)只改帧 UBO 内容 —— 同一 256B 缓冲,
        // 不参与构图哈希, 变化不触发重编(M3 着色器消费该段)。
        U.PostProcess[0] = Settings.PostProcess.BloomThreshold;
        U.PostProcess[1] = Settings.PostProcess.Exposure;
        U.PostProcess[2] = Settings.PostProcess.ToneMapParams;
        U.PostProcess[3] = Settings.PostProcess.SsaoParams;

        // ---- #10 TAA 重投影数据(上一帧抖动后 VP + 双帧抖动) ----
        U.PrevViewProj = PrevViewProj;
        U.JitterParams = {Jx, Jy, PrevJitterX, PrevJitterY};
        // 状态推进(下一帧消费; 每帧仅写当前槽位, 单写者安全)。
        storeMat4ColumnMajor(ViewProj, PrevViewProj);
        PrevJitterX = Jx;
        PrevJitterY = Jy;

        // ---- #11 雾(高度雾 + 体积雾; 场景 FogComponent → 帧 UBO) ----
        U.FogParams[0] = {Scene.fog().Color.r(), Scene.fog().Color.g(),
                          Scene.fog().Color.b(), Scene.fog().Density};
        U.FogParams[1] = {Scene.fog().HeightFalloff, Scene.fog().HeightStart,
                          Scene.fog().HeightEnd, Scene.fog().Enabled ? 1.0f : 0.0f};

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
                E.DirOrPos = {Dir.x(), Dir.y(), Dir.z(), SceneLightTypeDirectional};
            } else if (L.Type == scene::ELightType::Spot) {
                // 聚光: DirOrPos = 位置(w=2), DirOrPos2 = 光轴方向。
                infra::Vec3f const Dir = L.Direction.normalized(infra::Vec3f{0.0f, -1.0f, 0.0f});
                E.DirOrPos = {L.Position.x(), L.Position.y(), L.Position.z(), SceneLightTypeSpot};
                E.DirOrPos2 = {Dir.x(), Dir.y(), Dir.z(), 0.0f};
            } else if (L.Type == scene::ELightType::Rect) {
                // 矩形光(#6 MRP): DirOrPos = 中心(w=3); DirOrPos2/3 = 正交边向量
                // (L.Direction = 面法线; 半边长取 SourceRadius —— 无独立字段,
                // 复用为"半宽/半高"的等值近似, 命名上保持 v1 兼容)。
                infra::Vec3f const N = L.Direction.normalized(infra::Vec3f{0.0f, -1.0f, 0.0f});
                infra::Vec3f const Ref = std::abs(N.y()) < 0.99f
                                             ? infra::Vec3f{0.0f, 1.0f, 0.0f}
                                             : infra::Vec3f{1.0f, 0.0f, 0.0f};
                infra::Vec3f const Lx = infra::Vec3f::cross(N, Ref).normalized();
                infra::Vec3f const Ly = infra::Vec3f::cross(N, Lx).normalized();
                float const HalfSize = std::max(L.SourceRadius, 0.01f);
                E.DirOrPos = {L.Position.x(), L.Position.y(), L.Position.z(), SceneLightTypeRect};
                E.DirOrPos2 = {Lx.x() * HalfSize, Lx.y() * HalfSize, Lx.z() * HalfSize, HalfSize};
                E.DirOrPos3 = {Ly.x() * HalfSize, Ly.y() * HalfSize, Ly.z() * HalfSize, HalfSize};
            } else {
                E.DirOrPos = {L.Position.x(), L.Position.y(), L.Position.z(), SceneLightTypePoint};
            }
            E.ConeParams = {L.InnerCone, L.OuterCone, L.SourceRadius, L.Shadow.Bias};
            if (L.CastShadow && L.Type == scene::ELightType::Directional
                && ShadowGranted < ShadowBudget) {
                ShadowLightIndex = Count;                        // 与 build 的启用判定同序一致
                // #7 CSM: 单灯级联 VP 已改走 CSM UBO(binding3), 此处保持全零
                // (vert 的 LightClip 遗留输出已无消费方; 片元经 SampleCsmShadow)。
                ++ShadowGranted;
            }
            ++Count;
        }
        U.Count = Count;
        U.ShadowLightIndex = ShadowLightIndex;
        std::memcpy(Dst, &U, sizeof(U));
    }

    /** @brief #7 CSM UBO 写入(构建期; 矩阵/切片/图集参数来自 Build)。 */
    void writeCsmUniforms(uint8_t* Dst)
    {
        BuildContext const& B = Build;
        SceneCsmUniforms U{};
        for (uint32_t C = 0; C < MaxShadowCascades; ++C) {
            U.ShadowViewProj[C] = B.CsmViewProj[C];
        }
        U.CascadeSplits = B.CascadeSplits;
        uint32_t const GridW = B.CascadeCount >= 2 ? 2u : 1u;
        uint32_t const GridH = B.CascadeCount == 4 ? 2u : 1u;
        U.AtlasParams = {static_cast<float>(B.CascadeCount),
                         static_cast<float>(GridW),
                         static_cast<float>(GridH),
                         static_cast<float>(B.ShadowCellSize)};
        std::memcpy(Dst, &U, sizeof(U));
    }

    /** @brief #13 探头 UBO 写入(构建期; 探头盒/数组层基址来自场景)。 */
    void writeProbesUniforms(scene::RenderScene const& Scene, uint8_t* Dst)
    {
        SceneProbesUniforms U{};
        uint32_t Count = 0;
        for (scene::ReflectionProbeComponent const& P : Scene.probes()) {
            if (Count >= MaxSceneProbes) {
                break;
            }
            U.Probes[Count].Pos = {P.Position.x(), P.Position.y(), P.Position.z(), 0.0f};
            U.Probes[Count].HalfExtentLayer = {P.HalfExtent[0], P.HalfExtent[1], P.HalfExtent[2],
                                               static_cast<float>(Count * 6)};
            ++Count;
        }
        U.Count = Count;
        std::memcpy(Dst, &U, sizeof(U));
    }

    /** @brief #13 探头数组纹理(6×N 层 2D 数组; 探头数变化时重建)。 */
    bool ensureProbeArrayResources(scene::RenderScene const& Scene)
    {
        uint32_t const Layers = static_cast<uint32_t>(std::min<size_t>(Scene.probes().size(), MaxSceneProbes)) * 6;
        if (ProbeArrayView && ProbeLayerCount == Layers && Layers > 0) {
            return true;
        }
        if (Layers == 0) {
            ProbeArrayImage.reset();
            ProbeArrayView.reset();
            ProbeLayerCount = 0;
            return false;
        }
        rhi::RDevice& Device = Backend->device();
        ProbeArrayImage.reset();
        ProbeArrayView.reset();
        ProbeCaptureSize = std::max(Scene.probes().front().Resolution, 16u);
        rhi::ImageDescriptor Desc;
        Desc.Format = rhi::EFormat::RGBA16_Float;
        Desc.Dimension = rhi::EImageDimension::Texture2DArray;
        Desc.Width = ProbeCaptureSize;
        Desc.Height = ProbeCaptureSize;
        Desc.Depth = 1;
        Desc.MipLevels = 1;
        Desc.ArrayLayers = Layers;
        Desc.Samples = rhi::ESampleCount::Count1;
        Desc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Sampled)
            | rhi::EImageUsage_t::TransferDst;
        Desc.SharingMode = rhi::ESharingMode::Exclusive;
        Desc.Tiling = rhi::EImageTiling::Optimal;
        Desc.MemoryUsage = rhi::EMemoryUsage::GPUOnly;
        Desc.DebugName = "probe_array";
        ProbeArrayImage = Device.createImage(Desc);
        ProbeArrayView = ProbeArrayImage
                             ? Device.createImageView(rhi::ImageViewDescriptor{
                                   ProbeArrayImage, rhi::EFormat::RGBA16_Float,
                                   rhi::EImageDimension::Texture2DArray, rhi::EImageAspect::Color,
                                   0, 1, 0, Layers})
                             : nullptr;
        if (!ProbeArrayImage || !ProbeArrayView) {
            LOG_ERROR(LogSceneGraph, "探头数组纹理创建失败");
            ProbeArrayImage.reset();
            ProbeArrayView.reset();
            return false;
        }
        ProbeLayerCount = Layers;
        return true;
    }

    // ========================================================================
    // 阴影光 VP(#7 CSM): 级联子视锥 8 角点 → 光空间 AABB → 正交包围(±5m)
    // ========================================================================

    [[nodiscard]] infra::Mat4f computeCascadeLightViewProj(scene::CameraComponent const& Camera,
                                                           float Aspect,
                                                           infra::Vec3f const& LightDir,
                                                           float SplitNear, float SplitFar)
    {
        // 子视锥 8 角点(NDC 反变换; 深度端点按与相机投影一致的 0..1 映射
        // 换算到 [SplitNear, SplitFar])。
        float const N = Camera.Near;
        float const F = Camera.Far;
        auto ZToNdc = [&](float Z) { return (F / (F - N)) * (1.0f - N / Z); };
        float const NdcN = ZToNdc(std::max(SplitNear, N * 1.0001f));
        float const NdcF = ZToNdc(std::min(SplitFar, F * 0.9999f));
        infra::Mat4f const InvVP = Camera.viewProj(Aspect).inverse();
        std::array<infra::Vec3f, 8> Corners{};
        for (uint32_t I = 0; I < 8; ++I) {
            infra::Vec3f const Ndc{
                (I & 1) ? 1.0f : -1.0f,
                (I & 2) ? 1.0f : -1.0f,
                (I & 4) ? NdcF : NdcN,
            };
            infra::Vec4f const World = InvVP * infra::Vec4f(Ndc.x(), Ndc.y(), Ndc.z(), 1.0f);
            Corners[I] = {World.x() / World.w(), World.y() / World.w(), World.z() / World.w()};
        }

        infra::Vec3f Center{};
        for (infra::Vec3f const& C : Corners) {
            Center = Center + C;
        }
        Center = Center / 8.0f;

        infra::Vec3f const Dir = LightDir.normalized(infra::Vec3f{0.3f, 1.0f, 0.2f});
        infra::Vec3f const Up = std::abs(Dir.y()) > 0.99f
                                    ? infra::Vec3f{1.0f, 0.0f, 0.0f}
                                    : infra::Vec3f{0.0f, 1.0f, 0.0f};
        // 光眼在子视锥中心沿光方向前移(受光面最近深度写入; 见旧实现注释)。
        infra::Vec3f const Eye = Center + Dir * 100.0f;
        infra::Mat4f const LightView = infra::Mat4f::lookAt(Eye, Center, Up);

        infra::Vec3f LMin = LightView.transformPoint(Corners[0]);
        infra::Vec3f LMax = LMin;
        for (uint32_t I = 1; I < 8; ++I) {
            infra::Vec3f const P = LightView.transformPoint(Corners[I]);
            LMin = {std::min(LMin.x(), P.x()), std::min(LMin.y(), P.y()), std::min(LMin.z(), P.z())};
            LMax = {std::max(LMax.x(), P.x()), std::max(LMax.y(), P.y()), std::max(LMax.z(), P.z())};
        }
        float const NearZ = -LMax.z() - 5.0f;
        float const FarZ = -LMin.z() + 5.0f;
        infra::Mat4f const Ortho = infra::Mat4f::ortho(LMin.x(), LMax.x(), LMin.y(), LMax.y(), NearZ, FarZ);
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
        // #7 CSM: 每级联一个 pass(同一图集纹理的不同单元格视口; 级联 0
        // Clear 整图, 其余 Load=Load 保留已写格)。
        for (uint32_t C = 0; C < Build.CascadeCount; ++C) {
            rdg::DepthTargetDesc Depth;
            Depth.Resource = D.ShadowMap;
            Depth.ReadOnly = false;
            Depth.Load = (C == 0) ? rhi::ELoadOp::Clear : rhi::ELoadOp::Load;
            Depth.Store = rhi::EStoreOp::Store;   // 几何/调试 Pass 采样消费
            if (C == 0) {
                Depth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
            }
            std::array<rdg::RenderTargetDesc, 0> const NoColors{};
            std::string const Name = "shadow_c" + std::to_string(C);
            [[maybe_unused]] rdg::PassId const ShadowPassId = D.Graph.addRenderPass(
                Name, NoColors, Depth, [this, C](rdg::PassContext& Ctx) { recordShadow(Ctx, C); });
        }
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

    void declareDepthPrepass(ScenePassDeclare& D)
    {
        // 深度预填: 与几何 pass 同一组绘制参数(indirect args + 直绘兜底);
        // 恒在(即使 0 绘制也执行, 保证深度被 Clear → 几何/透明/调试
        // Load=Load 合法)。
        if (Build.DrawArgs.isValid()) {
            D.Graph.read(Build.DrawArgs, rdg::ERdgState::IndirectArgument);
        }
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.Depth;
        Depth.ReadOnly = false;
        Depth.Load = rhi::ELoadOp::Clear;
        Depth.Store = rhi::EStoreOp::Store;   // 几何/透明/调试 pass 相继 Load=Load
        Depth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
        std::array<rdg::RenderTargetDesc, 0> const NoColors{};
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addRenderPass(
            "depth_prepass", NoColors, Depth, [this](rdg::PassContext& Ctx) { recordDepthPrepass(Ctx); });
    }

    void declareGeometry(ScenePassDeclare& D)
    {
        // 评审修复(2026-12-24): 白图上传同步 token 的 read —— 白图/默认材质
        // 纹理/IBL 资源挂起上传或生成(startup pass 存在的帧)时, 本 pass 与
        // startup pass 建立显式 RAW 依赖。稳态帧(pending 全空)不声明, 零额外
        // 屏障开销。
        if ((WhiteUploadPending || !PendingDefaultUploads.empty() || BrdfLutPending || EnvPending)
            && Build.WhiteUploadSync.isValid()) {
            D.Graph.read(Build.WhiteUploadSync, rdg::ERdgState::CopyDst);
        }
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
        // 深度预 pass 已填深度: Load=Load(预 pass 恒 Clear → 内容有效);
        // 本管线写入关闭 + Equal 比较(同一 VS → 位精确)。
        Depth.Load = rhi::ELoadOp::Load;
        bool const HasDebug = Build.DebugLines != nullptr && !Build.DebugLines->lines().empty();
        bool const HasTransparent = !Build.TransparentSorted.empty();
        // #10: SSAO/TAA 在几何后采样深度 → 内容必须保留。
        bool const PostReadsDepth = Build.SsaoEnabled || Build.TaaEnabled;
        // 材质化实例在几何 pass 内写深度(见 ensureMaterialPipeline), 后续透明/
        // 雨/调试 pass 的深度测试需要它 → 有材质化实例时必须 Store。
        bool const HasMaterialized = !Build.MaterializedInstances.empty();
        Depth.Store = (HasDebug || HasTransparent || PostReadsDepth || HasMaterialized)
                          ? rhi::EStoreOp::Store
                          : rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const GeometryPassId = D.Graph.addRenderPass(
            "geometry", Colors, Depth, [this](rdg::PassContext& Ctx) { recordGeometry(Ctx); });
    }

    void declareTransparent(ScenePassDeclare& D)
    {
        if (Build.TransparentSorted.empty()) {
            return;
        }
        // 透明: SceneColor Load=Load(叠加), 深度 Load=Load(测试), 后→前
        // (build 期按视深排序)。
        std::array<rdg::RenderTargetDesc, 1> const Colors{
            rdg::RenderTargetDesc{D.SceneColor, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.Depth;
        Depth.ReadOnly = false;
        Depth.Load = rhi::ELoadOp::Load;
        Depth.Store = rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addRenderPass(
            "transparent", Colors, Depth, [this](rdg::PassContext& Ctx) { recordTransparent(Ctx); });
    }

    void declareSsao(ScenePassDeclare& D)
    {
        if (!Build.SsaoEnabled) {
            return;
        }
        // 深度采样(几何产出 → 本 pass 读); AO 输出为设备纹理(手工屏障),
        // RDG 仅承担排序: 写 token → blur/taa/composite 相继消费。
        D.Graph.read(D.Depth, rdg::ERdgState::ShaderReadOnly);
        if (Build.PostSync.isValid()) {
            D.Graph.write(Build.PostSync, rdg::ERdgState::CopyDst);
        }
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "ssao", [this](rdg::PassContext& Ctx) { recordSsao(Ctx); });
    }

    void declareSsaoBlur(ScenePassDeclare& D)
    {
        if (!Build.SsaoEnabled) {
            return;
        }
        if (Build.PostSync.isValid()) {
            D.Graph.read(Build.PostSync, rdg::ERdgState::CopyDst);   // ssao → 本 pass
            D.Graph.write(Build.PostSync, rdg::ERdgState::CopyDst);  // 本 pass → taa
        }
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "ssao_blur", [this](rdg::PassContext& Ctx) { recordSsaoBlur(Ctx); });
    }

    void declareTaa(ScenePassDeclare& D)
    {
        if (!Build.TaaEnabled) {
            return;
        }
        D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
        D.Graph.read(D.Depth, rdg::ERdgState::ShaderReadOnly);
        if (Build.PostSync.isValid()) {
            D.Graph.read(Build.PostSync, rdg::ERdgState::CopyDst);   // ssr → 本 pass
            D.Graph.write(Build.PostSync, rdg::ERdgState::CopyDst);  // 本 pass → composite
        }
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "taa", [this](rdg::PassContext& Ctx) { recordTaa(Ctx); });
    }

    void declareSsr(ScenePassDeclare& D)
    {
        if (!Build.SsrEnabled) {
            return;
        }
        D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
        D.Graph.read(D.Depth, rdg::ERdgState::ShaderReadOnly);
        if (Build.PostSync.isValid()) {
            D.Graph.read(Build.PostSync, rdg::ERdgState::CopyDst);   // blur → 本 pass
            D.Graph.write(Build.PostSync, rdg::ERdgState::CopyDst);  // 本 pass → taa
        }
        [[maybe_unused]] rdg::PassId const PassId = D.Graph.addComputePass(
            "ssr", [this](rdg::PassContext& Ctx) { recordSsr(Ctx); });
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
        // #10: SSAO/TAA 在本 pass 之后采样深度 → 内容必须保留(评审修复:
        // 原恒 DontCare, 后处理读到的深度未定义 → 满屏伪 AO)。
        Depth.Store = (Build.SsaoEnabled || Build.TaaEnabled) ? rhi::EStoreOp::Store
                                                              : rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const DebugPassId = D.Graph.addRenderPass(
            "debug_lines", Colors, Depth, [this](rdg::PassContext& Ctx) { recordDebugLines(Ctx); });
    }

    // ========================================================================
    // W6-2 降雨 pass: 雨滴模拟 + 实例化绘制
    // ========================================================================

    /** @brief 降雨 set0 布局 + 管线布局(取自 rain 清单 LayoutEntries)。 */
    bool ensureRainLayouts()
    {
        if (RainSet0Layout && RainPipelineLayout) {
            return true;
        }
        shaders::ShaderManifest const* Manifest = shaders::findBuiltinManifest(shaders::RainShader);
        if (!Manifest) {
            LOG_ERROR(LogSceneGraph, "rain 着色器清单缺失, 降雨管线创建中止");
            return false;
        }
        rhi::RDevice& Device = Backend->device();

        rhi::BindGroupLayoutDescriptor BglDesc;
        BglDesc.Entries = Manifest->LayoutEntries;
        BglDesc.DebugName = "rain_set0";
        RainSet0Layout = Device.createBindGroupLayout(BglDesc);
        if (!RainSet0Layout) {
            LOG_ERROR(LogSceneGraph, "降雨 set0 布局创建失败");
            return false;
        }

        rhi::PipelineLayoutDescriptor LayoutDesc;
        LayoutDesc.BindGroupLayouts = {RainSet0Layout};
        LayoutDesc.DebugName = "rain_pipeline_layout";
        RainPipelineLayout = Device.createPipelineLayout(LayoutDesc);
        if (!RainPipelineLayout) {
            LOG_ERROR(LogSceneGraph, "降雨管线布局创建失败");
            return false;
        }
        return true;
    }

    /** @brief 降雨管线: rain 着色器, 无顶点输入(SV_VertexID 展开), alpha 混合,
     *        深度测试开/写入关(雨不遮几何, 亦不被雨自遮挡)。 */
    std::shared_ptr<rhi::RPipeline> ensureRainPipeline()
    {
        if (RainPipeline) {
            return RainPipeline;
        }
        if (!ensureRainLayouts()) {
            return nullptr;
        }
        rhi::RDevice& Device = Backend->device();

        auto Vs = Backend->shaders().get(Device, shaders::RainShader, rhi::EShaderStage_t::Vertex);
        auto Ps = Backend->shaders().get(Device, shaders::RainShader, rhi::EShaderStage_t::Pixel);
        if (!Vs || !Ps) {
            LOG_ERROR(LogSceneGraph, "rain 着色器缺失, 降雨管线创建中止");
            return nullptr;
        }

        rhi::GraphicsPipelineDescriptor Desc;
        Desc.Layout = RainPipelineLayout;
        Desc.Rendering.ColorFormats[0] = rhi::EFormat::RGBA16_Float;
        Desc.Rendering.ColorAttachmentCount = 1;
        Desc.Rendering.DepthFormat = rhi::EFormat::D32_Float;
        Desc.Rendering.Samples = rhi::ESampleCount::Count1;
        Desc.Vertex = {Vs, {}};      // 无顶点输入: SV_VertexID 展开四边形
        Desc.Pixel = {Ps, {}};
        Desc.InputAssembly.Topology = rhi::EPrimitiveTopology::TriangleStrip;
        Desc.Rasterizer.Cull = rhi::ECullMode::None;
        Desc.Rasterizer.FrontFace = rhi::EFrontFace::CounterClockwise;
        Desc.DepthStencil.DepthTest = true;
        Desc.DepthStencil.DepthWrite = false;
        Desc.DepthStencil.DepthCompare = rhi::ECompareOp::Less;
        Desc.Blend.Attachments[0].Enable = true;
        Desc.Blend.Attachments[0].Color = {rhi::EBlendFactor::SrcAlpha, rhi::EBlendFactor::OneMinusSrcAlpha};
        Desc.Blend.Attachments[0].Alpha = {rhi::EBlendFactor::One, rhi::EBlendFactor::OneMinusSrcAlpha};
        Desc.DebugName = "rain_pipeline";
        RainPipeline = Device.createGraphicsPipeline(Desc);
        if (!RainPipeline) {
            LOG_ERROR(LogSceneGraph, "降雨管线创建失败");
        }
        return RainPipeline;
    }

    /** @brief 每槽位液滴/参数缓冲(容量不足时扩容; 旧缓冲 deferRelease 语义)。 */
    RainSlot& ensureRainSlot(uint32_t Slot, uint64_t DropCapacity)
    {
        if (Slot >= RainRing.size()) {
            RainRing.resize(Slot + 1);
        }
        RainSlot& S = RainRing[Slot];
        rhi::RDevice& Device = Backend->device();
        if (!S.Drops || S.DropCapacity < DropCapacity) {
            rhi::BufferDescriptor Desc;
            Desc.Size = DropCapacity * 32;   // RainDrop = Pos(16B) + Vel(16B)
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "rain_drops";
            std::shared_ptr<rhi::RBuffer> NewBuffer = Device.createBuffer(Desc);
            if (!NewBuffer) {
                LOG_ERROR(LogSceneGraph, "降雨液滴缓冲创建失败(槽位 {})", Slot);
                return S;
            }
            S.Drops = std::move(NewBuffer);
            S.DropsMapped = static_cast<uint8_t*>(S.Drops->map(0, Desc.Size));
            S.DropCapacity = DropCapacity;
            S.Set0 = nullptr;   // 缓冲更换 → 绑定组失效
        }
        if (!S.Uniforms) {
            rhi::BufferDescriptor Desc;
            Desc.Size = 48;   // RainUniforms 布局(Color + Params + Count + 3×pad)
            Desc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Uniform);
            Desc.MemoryUsage = rhi::EMemoryUsage::CPUToGPU;
            Desc.PersistentlyMapped = true;
            Desc.DebugName = "rain_uniforms";
            S.Uniforms = Device.createBuffer(Desc);
            if (S.Uniforms) {
                S.UniformsMapped = static_cast<uint8_t*>(S.Uniforms->map(0, Desc.Size));
            } else {
                LOG_ERROR(LogSceneGraph, "降雨参数 UBO 创建失败(槽位 {})", Slot);
            }
            S.Set0 = nullptr;
        }
        return S;
    }

    void declareRain(ScenePassDeclare& D)
    {
        scene::RainComponent const& Rain = Build.Scene ? Build.Scene->rain() : scene::RainComponent{};
        if (!Rain.Enabled || Rain.Intensity <= 0.0f) {
            return;
        }
        // 叠加绘制: SceneColor Load=Load, 深度 Load=Load(测试用, 不写)。
        std::array<rdg::RenderTargetDesc, 1> const Colors{
            rdg::RenderTargetDesc{D.SceneColor, rhi::ELoadOp::Load, rhi::EStoreOp::Store, std::nullopt},
        };
        rdg::DepthTargetDesc Depth;
        Depth.Resource = D.Depth;
        Depth.ReadOnly = true;
        Depth.Load = rhi::ELoadOp::Load;
        Depth.Store = rhi::EStoreOp::DontCare;
        [[maybe_unused]] rdg::PassId const RainPassId = D.Graph.addRenderPass(
            "rain", Colors, Depth, [this](rdg::PassContext& Ctx) { recordRain(Ctx); });
    }

    /** @brief 确定性液滴伪随机(LCG; 索引稳定 → 帧间一致)。 */
    static uint32_t RainHash(uint32_t Seed) noexcept
    {
        uint32_t X = Seed * 0x9E3779B9u + 0x7F4A7C15u;
        X ^= X >> 16;
        X *= 0x85EBCA6Bu;
        X ^= X >> 13;
        return X;
    }

    void recordRain(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.Scene) {
            return;
        }
        scene::RainComponent const& Rain = B.Scene->rain();
        if (!Rain.Enabled || Rain.Intensity <= 0.0f) {
            return;
        }
        float const Intensity = std::clamp(Rain.Intensity, 0.0f, 1.0f);
        uint32_t const DropCount =
            static_cast<uint32_t>(static_cast<float>(std::max(Rain.MaxDrops, 1u)) * Intensity);
        if (DropCount == 0) {
            return;
        }

        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        RainSlot& Slot = ensureRainSlot(B.View.FrameSlot, DropCount);
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureRainPipeline();
        if (!Ubo.FrameMapped || !Slot.DropsMapped || !Slot.UniformsMapped || !Pipeline || !Slot.Drops) {
            return;
        }

        // ---- 模拟推进(帧率无关: dt 钳制防后台恢复跳变) ----
        // dt 取渲染线程自身墙钟间隔(游戏 tick 可能是数千 Hz 的忙等循环, 其
        // DeltaSeconds 远小于渲染帧间隔 —— 直接采用会让雨滴慢上百倍); 钳制
        // 防后台恢复/窗口拖拽跳变。
        auto const Now = std::chrono::steady_clock::now();
        float Dt = 0.0f;
        if (RainLastFrameTimeValid) {
            Dt = std::chrono::duration<float>(Now - RainLastFrameTime).count();
        }
        RainLastFrameTime = Now;
        RainLastFrameTimeValid = true;
        Dt = std::clamp(Dt, 0.0f, 0.05f);
        infra::Vec3f const Min = Rain.AreaCenter - Rain.AreaHalfExtent;
        infra::Vec3f const Max = Rain.AreaCenter + Rain.AreaHalfExtent;
        float const RangeX = std::max(Max.x() - Min.x(), 0.001f);
        float const RangeZ = std::max(Max.z() - Min.z(), 0.001f);
        for (uint32_t I = 0; I < DropCount; ++I) {
            float* Pos = reinterpret_cast<float*>(Slot.DropsMapped + static_cast<uint64_t>(I) * 32);
            float* Vel = Pos + 4;
            uint32_t const Hash = RainHash(I * 2u + 1u);
            float const SpeedFactor = 0.75f + 0.5f * static_cast<float>(Hash & 0xFFFFu) / 65535.0f;
            float const Fall = Rain.FallSpeed * SpeedFactor;
            Pos[0] += Rain.WindX * Dt;
            Pos[1] -= Fall * Dt;
            Pos[2] += Rain.WindZ * Dt;
            if (Pos[1] < Min.y()) {
                // 越界重生: 顶部随机 XZ(确定性哈希 → 无跨帧闪烁)。
                uint32_t const XHash = RainHash(I * 2u + 3u);
                uint32_t const ZHash = RainHash(I * 2u + 5u);
                float const Rx = static_cast<float>(XHash & 0xFFFFu) / 65535.0f;
                float const Rz = static_cast<float>(ZHash & 0xFFFFu) / 65535.0f;
                Pos[0] = Min.x() + Rx * RangeX;
                Pos[1] = Max.y();
                Pos[2] = Min.z() + Rz * RangeZ;
            }
            Vel[0] = Rain.WindX;
            Vel[1] = -Fall;
            Vel[2] = Rain.WindZ;
            Vel[3] = 0.0f;
        }

        // ---- 参数 UBO(48B: Color + Params + Count + pad) ----
        {
            float* U = reinterpret_cast<float*>(Slot.UniformsMapped);
            U[0] = Rain.Color.r();
            U[1] = Rain.Color.g();
            U[2] = Rain.Color.b();
            U[3] = Rain.Color.a();
            U[4] = Intensity;                       // Params.x
            U[5] = 0.010f + 0.018f * Intensity;     // Params.y = 丝宽(米; 5m 处约 4-8px)
            U[6] = 0.55f + 0.55f * Intensity;       // Params.z = 丝长(米)
            U[7] = 1.0f;                            // Params.w = 开关
            uint32_t* UInt = reinterpret_cast<uint32_t*>(U + 8);
            UInt[0] = DropCount;
            UInt[1] = 0;
            UInt[2] = 0;
            UInt[3] = 0;
            Slot.Uniforms->flush(0, 48);
            Slot.Drops->flush(0, DropCount * 32);
        }

        // ---- set0 绑定组(帧 UBO + 参数 + 液滴; 液滴缓冲更换后重建) ----
        if (!Slot.Set0) {
            rhi::BindGroupDescriptor Desc;
            Desc.Layout = RainSet0Layout;
            Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::BufferBinding{Ubo.FrameBuffer, 0, FrameUboBytes}});
            Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::BufferBinding{Slot.Uniforms, 0, 48}});
            Desc.Entries.push_back(rhi::BindGroupEntry{2, 0, rhi::BufferBinding{Slot.Drops, 0, Slot.DropCapacity * 32}});
            Desc.DebugName = "rain_set0_group";
            Slot.Set0 = Backend->device().createBindGroup(Desc);
            if (!Slot.Set0) {
                LOG_ERROR(LogSceneGraph, "降雨绑定组创建失败");
                return;
            }
        }

        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{Slot.Set0};
        CommandList.bindBindGroups(RainPipelineLayout, 0, Groups);
        // 无顶点缓冲: 4 顶点 TriangleStrip × DropCount 实例(SV_InstanceID)。
        CommandList.draw(4, DropCount, 0, 0);
    }

    void declareBloom(ScenePassDeclare& D)
    {
        if (D.BloomEnabled) {
            // bright: HdrOutput → BloomA(半分辨率, soft-knee 提取)。
            if (!Build.TaaOutputUsed) {
                D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
            }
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
        // composite(恒在): HdrOutput + BloomA×Strength → (曝光/ACES/×AO) → backbuffer。
        if (!Build.TaaOutputUsed) {
            D.Graph.read(D.SceneColor, rdg::ERdgState::ShaderReadOnly);
        }
        // composite 采样深度做高度雾(bloom_composite.frag set0/binding3 DepthTex):
        // 必须在此声明读, RDG 才会把深度图从附件布局切到 SHADER_READ_ONLY ——
        // 否则 SSAO/TAA/SSR 关闭时深度停留在 DEPTH_STENCIL_ATTACHMENT, 每次
        // composite draw 触发校验错误(VUID-vkCmdDraw-imageLayout-00344)。
        D.Graph.read(D.Depth, rdg::ERdgState::ShaderReadOnly);
        // 后处理链顺序: ssao → blur → taa → composite(经 PostSync token)。
        if (Build.PostSync.isValid()) {
            D.Graph.read(Build.PostSync, rdg::ERdgState::CopyDst);
        }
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

    void recordShadow(rdg::PassContext& Ctx, uint32_t Cascade)
    {
        BuildContext const& B = Build;
        if (!B.ShadowEnabled || !B.Scene || Cascade >= B.CascadeCount) {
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

        // #7 CSM: 视口 = 图集单元格(正向视口 y 向下; 与片元采样约定一致)。
        uint32_t const GridW = B.CascadeCount >= 2 ? 2u : 1u;
        uint32_t const Cell = B.ShadowCellSize;
        uint32_t const Col = Cascade % GridW;
        uint32_t const Row = Cascade / GridW;
        std::array<rhi::Viewport, 1> const Viewports{
            rhi::Viewport{static_cast<float>(Col * Cell), static_cast<float>(Row * Cell),
                          static_cast<float>(Cell), static_cast<float>(Cell), 0.0f, 1.0f}};
        CommandList.setViewports(Viewports);
        std::array<rhi::RenderArea, 1> const Scissors{
            rhi::RenderArea{static_cast<int32_t>(Col * Cell), static_cast<int32_t>(Row * Cell),
                            Cell, Cell}};
        CommandList.setScissors(Scissors);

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
            // #7 CSM: 级联索引(offset 80, 4B)。
            CommandList.pushConstants(ShadowPipelineLayout,
                              infra::Flags<rhi::EShaderStage_t>(rhi::EShaderStage_t::Vertex),
                              ShadowPushCascadeOffset,
                              std::span<std::byte const>{
                                  reinterpret_cast<std::byte const*>(&Cascade), sizeof(Cascade)});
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

        // H9 材质接线: 管线含材质集合(set2)时先绑默认材质组 —— 着色器静态
        // 使用 Material UBO, 间接/兜底/非索引路径不绑 set2 会读未定义描述符
        // (黑图)。材质化实例随后按材质覆盖 set2。
        if (MaterialSet2Layout) {
            std::shared_ptr<rhi::RBindGroup> DefaultGroup = ensureDefaultMaterialGroup();
            if (DefaultGroup) {
                std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Set2{DefaultGroup};
                CommandList.bindBindGroups(GeometryPipelineLayout, 2, Set2);
            }
        }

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
        // 评审修复(2026-12-24): GPU 剔除预算外索引网格兜底直绘 —— 钳制后
        // SSBO 仍含全量实例(build 先填 SSBO 后钳 InstanceCount), 但 cull 只
        // 处理前 InstanceCount 个、索引网格只有 indirect 路径 → SsboIndex ≥
        // InstanceCount 的索引实例此前整帧不绘制(注释"CPU 直绘路径不受影响"
        // 与实现不符: 非索引实例有直绘, 索引实例没有)。兜底: 无剔除地 CPU
        // 直绘(firstInstance = SSBO 槽, 与 scene_unlit.vert 的 SV_InstanceID
        // 寻址一致, set1 实例 SSBO 已含全量实例)。CullClearFailed 时跳过
        // (保留既有安全语义: 清零失败即本帧禁画全部索引网格)。
        bool const OverflowFallback = !B.CullClearFailed && B.FullInstanceCount > B.InstanceCount
            && std::any_of(B.Instances.begin() + B.InstanceCount, B.Instances.end(),
                           [](BuildContext::CpuInstance const& I) {
                               return I.Indexed && !I.Material.isValid() && !I.Transparent;   // H9/#3: 走直绘路径
                           });
        if ((DrawCount > 0 && Args && B.SharedIndexBuffer) || (OverflowFallback && B.SharedIndexBuffer)) {
            CommandList.bindIndexBuffer(B.SharedIndexBuffer, 0, rhi::EIndexFormat::UInt32);
        }
        if (DrawCount > 0 && Args && B.SharedIndexBuffer) {
            for (uint32_t I = 0; I < DrawCount; ++I) {
                // RHI drawIndexedIndirect 硬编码 drawCount=1、stride 由绑定的
                // UInt32 索引缓冲导出(20B): 每个可见实例一次调用, 语义与
                // 单次多 draw 相同。
                // TODO(评审 2026-12-24): RHI 尚无支持 drawCount 的批量
                // drawIndexedIndirect 接口 —— 每帧调用次数上限 =
                // MaxGpuCullInstances(4096); 接口支持后改为单次多 draw。
                CommandList.drawIndexedIndirect(Args, static_cast<uint64_t>(I) * SceneDrawArgsStride);
            }
        }
        if (OverflowFallback && B.SharedIndexBuffer) {
            for (BuildContext::CpuInstance const& Inst : B.Instances) {
                if (!Inst.Indexed || Inst.SsboIndex < B.InstanceCount
                    || Inst.Material.isValid() || Inst.Transparent) {   // H9/#3: 走下方直绘路径
                    continue;
                }
                CommandList.drawIndexed(Inst.IndexCount, 1, Inst.FirstIndex,
                                        static_cast<int32_t>(Inst.VertexOffset), Inst.SsboIndex);
            }
        }

        // 非索引网格: CPU 直绘(firstInstance = 实例 SSBO 槽, VS 经
        // SV_InstanceID 读取 Model/BaseColor)。材质化/透明实例走各自路径。
        for (BuildContext::CpuInstance const& Inst : B.Instances) {
            if (Inst.Indexed || Inst.Material.isValid() || Inst.Transparent) {
                continue;
            }
            CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
        }

        // ---- H9 材质接线: 材质化实例按 (着色器, 材质句柄) 分组 CPU 直绘
        //      (管线按模板着色器名切换 —— H9-1; set2 每材质绑定一次; 绑定
        //      失败回落默认材质组; 默认组不可用则跳过) ----
        if (!B.MaterializedInstances.empty()) {
            material::MaterialInstanceHandle BoundMaterial{};
            std::string_view BoundShader{};
            std::shared_ptr<rhi::RBindGroup> BoundGroup;
            std::shared_ptr<rhi::RPipeline> CurrentPipeline = Pipeline;
            material::MaterialLibrary& MaterialLibrary = Backend->materials();
            for (uint32_t Idx : B.MaterializedInstances) {
                BuildContext::CpuInstance const& Inst = B.Instances[Idx];
                if (Inst.Transparent) {
                    continue;   // #3: 透明实例走透明 pass
                }
                // H9-1: 材质模板的着色器决定管线; 无效/缺省 → scene_unlit。
                std::string_view ShaderName = shaders::SceneUnlitShader;
                if (material::MaterialInstance const* MatInst = MaterialLibrary.get(Inst.Material)) {
                    if (material::MaterialTemplate const* MatTpl = MaterialLibrary.get(MatInst->Template)) {
                        if (!MatTpl->Desc.Shader.empty()) {
                            ShaderName = MatTpl->Desc.Shader;
                        }
                    }
                }
                if (ShaderName != BoundShader) {
                    BoundShader = ShaderName;
                    CurrentPipeline = ShaderName == shaders::SceneUnlitShader
                                          ? Pipeline
                                          : ensureMaterialPipeline(ShaderName);
                    if (!CurrentPipeline) {
                        continue;
                    }
                    CommandList.bindPipeline(CurrentPipeline);
                    // 管线切换后重绑 set0/set1(布局对象一致, 绑定组可复用;
                    // 每次着色器切换一次, 代价可忽略)。
                    CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);
                    if (MaterialSet2Layout) {
                        std::shared_ptr<rhi::RBindGroup> DefaultGroup = ensureDefaultMaterialGroup();
                        if (DefaultGroup) {
                            std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Set2{DefaultGroup};
                            CommandList.bindBindGroups(GeometryPipelineLayout, 2, Set2);
                        }
                    }
                    BoundMaterial = {};
                    BoundGroup = nullptr;   // 强制重绑材质
                }
                if (Inst.Material != BoundMaterial || !BoundGroup) {
                    BoundMaterial = Inst.Material;
                    BoundGroup = Backend->binder().bind(MaterialLibrary, Inst.Material,
                                                        &Backend->textures());
                    if (!BoundGroup) {
                        BoundGroup = ensureDefaultMaterialGroup();   // 默认材质兜底
                    }
                    if (!BoundGroup) {
                        continue;
                    }
                    std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Set2{BoundGroup};
                    CommandList.bindBindGroups(GeometryPipelineLayout, 2, Set2);
                }
                if (Inst.Indexed) {
                    if (!B.SharedIndexBuffer) {
                        continue;
                    }
                    CommandList.bindIndexBuffer(B.SharedIndexBuffer, 0, rhi::EIndexFormat::UInt32);
                    CommandList.drawIndexed(Inst.IndexCount, 1, Inst.FirstIndex,
                                            static_cast<int32_t>(Inst.VertexOffset), Inst.SsboIndex);
                } else {
                    CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
                }
            }
        }
    }

    void recordDepthPrepass(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.Scene) {
            return;
        }
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureDepthPrepassPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureFrameBindGroup(Ubo, Ctx);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureGeometrySet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1) {
            return;
        }
        if (!B.SharedVertexBuffer) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{B.SharedVertexBuffer, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);

        // 与几何 pass 同一绘制集合(透明实例除外 —— 不写深度); 材质化实例
        // 走 CPU 直绘(不进 cull args)。
        std::shared_ptr<rhi::RBuffer> const Args = Ctx.buffer(B.DrawArgs);
        uint32_t const DrawCount = B.CullClearFailed ? 0u : std::min(B.PreviousVisibleCount, B.InstanceCount);
        bool const OverflowFallback = !B.CullClearFailed && B.FullInstanceCount > B.InstanceCount
            && std::any_of(B.Instances.begin() + B.InstanceCount, B.Instances.end(),
                           [](BuildContext::CpuInstance const& I) {
                               return I.Indexed && !I.Material.isValid() && !I.Transparent;
                           });
        if ((DrawCount > 0 && Args && B.SharedIndexBuffer) || (OverflowFallback && B.SharedIndexBuffer)) {
            CommandList.bindIndexBuffer(B.SharedIndexBuffer, 0, rhi::EIndexFormat::UInt32);
        }
        if (DrawCount > 0 && Args && B.SharedIndexBuffer) {
            for (uint32_t I = 0; I < DrawCount; ++I) {
                CommandList.drawIndexedIndirect(Args, static_cast<uint64_t>(I) * SceneDrawArgsStride);
            }
        }
        if (OverflowFallback && B.SharedIndexBuffer) {
            for (BuildContext::CpuInstance const& Inst : B.Instances) {
                if (!Inst.Indexed || Inst.SsboIndex < B.InstanceCount
                    || Inst.Material.isValid() || Inst.Transparent) {
                    continue;
                }
                CommandList.drawIndexed(Inst.IndexCount, 1, Inst.FirstIndex,
                                        static_cast<int32_t>(Inst.VertexOffset), Inst.SsboIndex);
            }
        }
        for (BuildContext::CpuInstance const& Inst : B.Instances) {
            if (Inst.Indexed || Inst.Material.isValid() || Inst.Transparent) {
                continue;
            }
            CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
        }
        // 材质化实例(每材质着色器)不进深度预 pass: 材质片元可 alpha discard,
        // 无片元的预 pass 会把整张卡片写深度, 裁掉区域会遮住后面的几何体;
        // 它们由几何 pass 的材质管线自行 Less 测试 + 写深度。
    }

    void recordTransparent(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        if (!B.Scene || B.TransparentSorted.empty()) {
            return;
        }
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureTransparentPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureFrameBindGroup(Ubo, Ctx);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureGeometrySet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1 || !B.SharedVertexBuffer) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{B.SharedVertexBuffer, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);

        // 默认材质组兜底(透明实例可能无材质; 材质化透明实例按材质切换)。
        material::MaterialInstanceHandle BoundMaterial{};
        std::shared_ptr<rhi::RBindGroup> BoundGroup;
        for (uint32_t Idx : B.TransparentSorted) {
            BuildContext::CpuInstance const& Inst = B.Instances[Idx];
            if (Inst.Material != BoundMaterial || !BoundGroup) {
                BoundMaterial = Inst.Material;
                BoundGroup = Inst.Material.isValid()
                                 ? Backend->binder().bind(Backend->materials(), Inst.Material,
                                                          &Backend->textures())
                                 : nullptr;
                if (!BoundGroup) {
                    BoundGroup = ensureDefaultMaterialGroup();
                }
                if (!BoundGroup) {
                    continue;
                }
                std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Set2{BoundGroup};
                CommandList.bindBindGroups(GeometryPipelineLayout, 2, Set2);
            }
            if (Inst.Indexed) {
                if (!B.SharedIndexBuffer) {
                    continue;
                }
                CommandList.bindIndexBuffer(B.SharedIndexBuffer, 0, rhi::EIndexFormat::UInt32);
                CommandList.drawIndexed(Inst.IndexCount, 1, Inst.FirstIndex,
                                        static_cast<int32_t>(Inst.VertexOffset), Inst.SsboIndex);
            } else {
                CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
            }
        }
    }

    void recordSsao(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureSsaoLayouts() ? SsaoPipeline : nullptr;
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        if (!Pipeline || !DepthView || !SsaoView || !ensureDepthSampler()) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        // 手工屏障(设备纹理): 上帧 composite 采样后为 ShaderReadOnly → 本帧写。
        rhi::ImageBarrier ToWrite{SsaoImage, rhi::EResourceState::ShaderReadOnly,
                                  rhi::EResourceState::ShaderStorage,
                                  {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                  std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));

        rhi::BindGroupDescriptor Desc;
        Desc.Layout = SsaoLayout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::BufferBinding{Ubo.FrameBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::CombinedImageSamplerBinding{DepthView, DepthSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{2, 0, rhi::StorageTextureBinding{SsaoView}});
        Desc.DebugName = "ssao_bindgroup";
        std::shared_ptr<rhi::RBindGroup> const Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            return;
        }
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{Group};
        CommandList.bindBindGroups(SsaoPipelineLayout, 0, Groups);
        CommandList.dispatch((SsaoWidth + 7) / 8, (SsaoHeight + 7) / 8, 1);
    }

    void recordSsaoBlur(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureSsaoBlurLayouts() ? SsaoBlurPipeline : nullptr;
        if (!Pipeline || !SsaoView || !SsaoBlurView) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        // 模糊输出写侧(内容下帧被 ssao 覆盖? 否 —— blur 输出仅 composite 采样,
        // 保持简单: 每帧 ShaderReadOnly → ShaderStorage)。
        rhi::ImageBarrier ToWrite{SsaoBlurImage, rhi::EResourceState::ShaderReadOnly,
                                  rhi::EResourceState::ShaderStorage,
                                  {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                  std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));

        rhi::BindGroupDescriptor Desc;
        Desc.Layout = SsaoBlurLayout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::StorageTextureBinding{SsaoView}});
        Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::StorageTextureBinding{SsaoBlurView}});
        Desc.DebugName = "ssao_blur_bindgroup";
        std::shared_ptr<rhi::RBindGroup> const Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            return;
        }
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{Group};
        CommandList.bindBindGroups(SsaoBlurPipelineLayout, 0, Groups);
        CommandList.dispatch((SsaoWidth + 7) / 8, (SsaoHeight + 7) / 8, 1);

        // 写后 → 可采样(composite 消费)。
        rhi::ImageBarrier ToRead{SsaoBlurImage, rhi::EResourceState::ShaderStorage,
                                 rhi::EResourceState::ShaderReadOnly,
                                 {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                 std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
    }

    void recordSsr(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureSsrLayouts() ? SsrPipeline : nullptr;
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const SceneView = Ctx.view(B.SceneColor);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        if (!Pipeline || !SceneView || !DepthView || !SsrView || !ensureDepthSampler()
            || !ensureBloomLinearSampler()) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        // 手工屏障(设备纹理): 上帧 composite 采样后 ShaderReadOnly → 本帧写。
        rhi::ImageBarrier ToWrite{SsrImage, rhi::EResourceState::ShaderReadOnly,
                                  rhi::EResourceState::ShaderStorage,
                                  {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                  std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));

        rhi::BindGroupDescriptor Desc;
        Desc.Layout = SsrLayout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::BufferBinding{Ubo.FrameBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::CombinedImageSamplerBinding{SceneView, BloomLinearSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{2, 0, rhi::CombinedImageSamplerBinding{DepthView, DepthSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{3, 0, rhi::StorageTextureBinding{SsrView}});
        Desc.DebugName = "ssr_bindgroup";
        std::shared_ptr<rhi::RBindGroup> const Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            return;
        }
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{Group};
        CommandList.bindBindGroups(SsrPipelineLayout, 0, Groups);
        CommandList.dispatch((B.View.Width + 7) / 8, (B.View.Height + 7) / 8, 1);

        rhi::ImageBarrier ToRead{SsrImage, rhi::EResourceState::ShaderStorage,
                                 rhi::EResourceState::ShaderReadOnly,
                                 {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                 std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
    }

    void recordTaa(rdg::PassContext& Ctx)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureTaaLayouts() ? TaaPipeline : nullptr;
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const CurrentView = Ctx.view(B.SceneColor);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        if (!Pipeline || !CurrentView || !DepthView || !TaaOutputView
            || !B.TaaReadHistory || !B.TaaWriteHistory || !ensureDepthSampler()
            || !ensureBloomLinearSampler()) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;

        // 历史写侧: ShaderReadOnly → ShaderStorage(跨帧布局转换; 首帧 Undefined)。
        bool const WriteValid = TaaHistoryValid[TaaHistoryParity ^ 1];
        if (!WriteValid) {
            rhi::ImageBarrier ToWrite{TaaHistoryImages[TaaHistoryParity ^ 1],
                                      rhi::EResourceState::Undefined,
                                      rhi::EResourceState::ShaderStorage,
                                      {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                      std::nullopt, std::nullopt};
            CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToWrite, 1));
        }
        if (!TaaHistoryValid[TaaHistoryParity]) {
            rhi::ImageBarrier ToRead{TaaHistoryImages[TaaHistoryParity],
                                     rhi::EResourceState::Undefined,
                                     rhi::EResourceState::ShaderReadOnly,
                                     {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                     std::nullopt, std::nullopt};
            CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
        }
        // 输出写侧: 上帧 bloom/composite 采样后 ShaderReadOnly → 本帧写。
        rhi::ImageBarrier ToOutWrite{TaaOutputImage, rhi::EResourceState::ShaderReadOnly,
                                     rhi::EResourceState::ShaderStorage,
                                     {rhi::EImageAspect::Color, 0, 1, 0, 1},
                                     std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToOutWrite, 1));

        rhi::BindGroupDescriptor Desc;
        Desc.Layout = TaaLayout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::BufferBinding{Ubo.FrameBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::CombinedImageSamplerBinding{CurrentView, BloomLinearSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{2, 0, rhi::CombinedImageSamplerBinding{B.TaaReadHistory, BloomLinearSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{3, 0, rhi::CombinedImageSamplerBinding{DepthView, DepthSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{4, 0, rhi::StorageTextureBinding{TaaOutputView}});
        Desc.Entries.push_back(rhi::BindGroupEntry{5, 0, rhi::StorageTextureBinding{B.TaaWriteHistory}});
        Desc.DebugName = "taa_bindgroup";
        std::shared_ptr<rhi::RBindGroup> const Group = Backend->device().createBindGroup(Desc);
        if (!Group) {
            return;
        }
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Groups{Group};
        CommandList.bindBindGroups(TaaPipelineLayout, 0, Groups);
        CommandList.dispatch((B.View.Width + 7) / 8, (B.View.Height + 7) / 8, 1);

        // 历史写侧/输出 → ShaderReadOnly(下帧读)。
        std::array<rhi::ImageBarrier, 2> const ToRead{{
            {TaaHistoryImages[TaaHistoryParity ^ 1], rhi::EResourceState::ShaderStorage,
             rhi::EResourceState::ShaderReadOnly, {rhi::EImageAspect::Color, 0, 1, 0, 1},
             std::nullopt, std::nullopt},
            {TaaOutputImage, rhi::EResourceState::ShaderStorage,
             rhi::EResourceState::ShaderReadOnly, {rhi::EImageAspect::Color, 0, 1, 0, 1},
             std::nullopt, std::nullopt},
        }};
        CommandList.imageBarriers(ToRead);
        TaaHistoryValid[TaaHistoryParity ^ 1] = true;
    }

    // ========================================================================
    // #13 反射探头捕获(每探头 6 面: 预 pass + 几何 + blit 到探头数组层)
    // ========================================================================

    static constexpr std::array<infra::Vec3f, 6> CaptureFaceDirs{{
        {1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
        {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f},
    }};
    static constexpr std::array<infra::Vec3f, 6> CaptureFaceUps{{
        {0.0f, -1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f}, {0.0f, -1.0f, 0.0f}, {0.0f, -1.0f, 0.0f},
    }};

    /** @brief 捕获面 UBO 写入(面相机 VP; 录制期 CPU 直写持久映射)。 */
    void writeCaptureUbo(FrameUboSlot& S, uint32_t ProbeIdx, uint32_t Face)
    {
        scene::ReflectionProbeComponent const& P = Build.Scene->probes()[ProbeIdx];
        scene::CameraComponent Cam;
        Cam.Position = P.Position;
        Cam.LookAt = P.Position + CaptureFaceDirs[Face];
        Cam.FovYRadians = 1.5707963f;   // 90°
        Cam.Near = 0.05f;
        Cam.Far = 100.0f;
        infra::Mat4f const View = infra::Mat4f::lookAt(P.Position, Cam.LookAt, CaptureFaceUps[Face]);
        infra::Mat4f const Proj = Cam.proj(1.0f);
        infra::Mat4f const VP = Proj * View;

        ScenePerFrameUniforms U{};
        storeMat4ColumnMajor(VP, U.ViewProj);
        storeMat4ColumnMajor(VP.inverse(), U.InvViewProj);
        U.CameraPos = {P.Position.x(), P.Position.y(), P.Position.z(), 1.0f};
        U.ViewParams = {0.05f, 100.0f, static_cast<float>(ProbeCaptureSize),
                        static_cast<float>(ProbeCaptureSize)};
        U.FrameParams = {static_cast<float>(Build.View.FrameIndex), 0.0f, 0.0f,
                         static_cast<float>(Build.ShadowMapSize)};
        U.Ambient = {0.15f, 0.15f, 0.18f, 0.0f};
        std::memcpy(S.CaptureMapped, &U, sizeof(U));
    }

    /** @brief 捕获面 set0 绑定组(b0 = 捕获 UBO; 其余与主帧组一致; 每槽位缓存)。 */
    std::shared_ptr<rhi::RBindGroup> ensureCaptureBindGroup(FrameUboSlot& S)
    {
        if (S.CaptureBindGroup) {
            return S.CaptureBindGroup;
        }
        if (!ensureSharedLayout() || !S.CaptureBuffer || !S.LightsBuffer || !S.CsmBuffer
            || !S.ProbeBuffer || !ensureIblSampler() || !ensureShadowWhite()
            || !ensureDepthSampler()) {
            return nullptr;
        }
        std::shared_ptr<rhi::RImageView> const EnvView = EnvSampleView ? EnvSampleView : DefaultEnvCubeView;
        std::shared_ptr<rhi::RImageView> const LutView = BrdfLutView ? BrdfLutView : DefaultLutView;
        std::shared_ptr<rhi::RImageView> const ProbeView = ProbeArrayView ? ProbeArrayView : EnvView;
        if (!EnvView || !LutView || !ProbeView) {
            return nullptr;
        }
        rhi::BindGroupDescriptor Desc;
        Desc.Layout = Set0Layout;
        Desc.Entries.push_back(rhi::BindGroupEntry{0, 0, rhi::BufferBinding{S.CaptureBuffer, 0, FrameUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{1, 0, rhi::BufferBinding{S.LightsBuffer, 0, LightsUboBytes}});
        Desc.Entries.push_back(rhi::BindGroupEntry{2, 0, rhi::CombinedImageSamplerBinding{ShadowWhiteView, ShadowCompareSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{SceneCsmUboBinding, 0, rhi::BufferBinding{S.CsmBuffer, 0, sizeof(SceneCsmUniforms)}});
        Desc.Entries.push_back(rhi::BindGroupEntry{SceneEnvBinding, 0, rhi::CombinedImageSamplerBinding{EnvView, IblSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{SceneBrdfLutBinding, 0, rhi::CombinedImageSamplerBinding{LutView, IblSampler}});
        Desc.Entries.push_back(rhi::BindGroupEntry{SceneProbeUboBinding, 0, rhi::BufferBinding{S.ProbeBuffer, 0, sizeof(SceneProbesUniforms)}});
        Desc.Entries.push_back(rhi::BindGroupEntry{SceneProbeArrayBinding, 0, rhi::CombinedImageSamplerBinding{ProbeView, IblSampler}});
        Desc.DebugName = "probe_capture_bindgroup";
        S.CaptureBindGroup = Backend->device().createBindGroup(Desc);
        if (!S.CaptureBindGroup) {
            LOG_ERROR(LogSceneGraph, "捕获面 bind group 创建失败");
        }
        return S.CaptureBindGroup;
    }

    /** @brief 捕获绘制(共用; 不剔除, 全量不透明实例 CPU 直绘)。 */
    void recordCaptureDraws(rhi::RCommandList& CommandList)
    {
        BuildContext const& B = Build;
        std::shared_ptr<rhi::RBuffer> const SharedVb = Backend->meshes().sharedVertexBuffer();
        std::shared_ptr<rhi::RBuffer> const SharedIb = Backend->meshes().sharedIndexBuffer();
        if (!SharedVb) {
            return;
        }
        std::array<rhi::VertexBufferBinding, 1> const VertexBuffers{
            rhi::VertexBufferBinding{SharedVb, 0}};
        CommandList.bindVertexBuffers(0, VertexBuffers);
        for (BuildContext::CpuInstance const& Inst : B.Instances) {
            if (Inst.Transparent) {
                continue;
            }
            if (Inst.Indexed) {
                if (!SharedIb) {
                    continue;
                }
                CommandList.bindIndexBuffer(SharedIb, 0, rhi::EIndexFormat::UInt32);
                CommandList.drawIndexed(Inst.IndexCount, 1, Inst.FirstIndex,
                                        static_cast<int32_t>(Inst.VertexOffset), Inst.SsboIndex);
            } else {
                CommandList.draw(Inst.VertexCount, 1, Inst.VertexOffset, Inst.SsboIndex);
            }
        }
    }

    void recordProbeCapturePrepass(rdg::PassContext& Ctx, uint32_t ProbeIdx, uint32_t Face)
    {
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureDepthPrepassPipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(Build.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureCaptureBindGroup(Ubo);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureGeometrySet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1 || !Ubo.CaptureMapped) {
            return;
        }
        writeCaptureUbo(Ubo, ProbeIdx, Face);
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);
        recordCaptureDraws(CommandList);
    }
    void recordProbeCaptureGeometry(rdg::PassContext& Ctx, uint32_t ProbeIdx, uint32_t Face)
    {
        std::shared_ptr<rhi::RPipeline> const Pipeline = ensureScenePipeline();
        FrameUboSlot& Ubo = ensureFrameUbo(Build.View.FrameSlot);
        std::shared_ptr<rhi::RBindGroup> const Set0 = ensureCaptureBindGroup(Ubo);
        std::shared_ptr<rhi::RBindGroup> const Set1 = ensureGeometrySet1Group(Ctx);
        if (!Pipeline || !Set0 || !Set1 || !Ubo.CaptureMapped) {
            return;
        }
        writeCaptureUbo(Ubo, ProbeIdx, Face);
        rhi::RCommandList& CommandList = Ctx.CommandList;
        CommandList.bindPipeline(Pipeline);
        std::array<std::shared_ptr<rhi::RBindGroup>, 2> const Groups{Set0, Set1};
        CommandList.bindBindGroups(GeometryPipelineLayout, 0, Groups);
        // 默认材质组(set2; 着色器静态使用 Material UBO)。
        if (MaterialSet2Layout) {
            std::shared_ptr<rhi::RBindGroup> DefaultGroup = ensureDefaultMaterialGroup();
            if (DefaultGroup) {
                std::array<std::shared_ptr<rhi::RBindGroup>, 1> const Set2{DefaultGroup};
                CommandList.bindBindGroups(GeometryPipelineLayout, 2, Set2);
            }
        }
        recordCaptureDraws(CommandList);
    }

    void recordProbeCaptureCopy(rdg::PassContext& Ctx, uint32_t ProbeIdx, uint32_t Face)
    {
        std::shared_ptr<rhi::RImage> const Src = Ctx.image(Build.ProbeCaptureRT);
        if (!Src || !ProbeArrayImage) {
            return;
        }
        rhi::RCommandList& CommandList = Ctx.CommandList;
        // 探头数组层: ShaderReadOnly → TransferDst(blit 目标; 首帧 Undefined)。
        rhi::ImageBarrier ToDst{ProbeArrayImage, rhi::EResourceState::ShaderReadOnly,
                                rhi::EResourceState::CopyDst,
                                {rhi::EImageAspect::Color, 0, 1, 0, ProbeLayerCount},
                                std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToDst, 1));
        uint32_t const Layer = ProbeIdx * 6 + Face;
        rhi::ImageBlitRegion Region;
        Region.Source = {rhi::EImageAspect::Color, 0, 1, 0, 1};
        Region.Destination = {rhi::EImageAspect::Color, 0, 1, Layer, 1};
        uint32_t const S = ProbeCaptureSize;
        Region.SourceOffsets = {rhi::ImageOffset3D{0, 0, 0},
                                rhi::ImageOffset3D{static_cast<int32_t>(S), static_cast<int32_t>(S), 1}};
        Region.DestinationOffsets = {rhi::ImageOffset3D{0, 0, 0},
                                     rhi::ImageOffset3D{static_cast<int32_t>(S), static_cast<int32_t>(S), 1}};
        // 捕获 RT → 探头数组层(blit 源为 RDG 瞬态, 状态已由 RDG 转 CopySrc)。
        CommandList.blitImage(Src, ProbeArrayImage,
                              std::span<rhi::ImageBlitRegion const>(&Region, 1),
                              rhi::EFilterMode::Linear);
        rhi::ImageBarrier ToRead{ProbeArrayImage, rhi::EResourceState::CopyDst,
                                 rhi::EResourceState::ShaderReadOnly,
                                 {rhi::EImageAspect::Color, 0, 1, 0, ProbeLayerCount},
                                 std::nullopt, std::nullopt};
        CommandList.imageBarriers(std::span<rhi::ImageBarrier const>(&ToRead, 1));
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
            V0.U = 0.0f; V0.V = 0.0f;   // v2 布局: 调试线无 UV
            V1.PositionX = L.To.x(); V1.PositionY = L.To.y(); V1.PositionZ = L.To.z();
            V1.NormalX = 0.0f; V1.NormalY = 0.0f; V1.NormalZ = 0.0f;
            V1.R = L.Color.r(); V1.G = L.Color.g(); V1.B = L.Color.b(); V1.A = L.Color.a();
            V1.U = 0.0f; V1.V = 0.0f;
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
        std::shared_ptr<rhi::RImageView> const SceneView = B.TaaOutputUsed
                                                               ? TaaOutputView
                                                               : Ctx.view(B.SceneColor);
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        std::shared_ptr<rhi::RBindGroup> const BindGroup =
            ensureBloomBindGroup(SceneView, nullptr, SceneView, DepthView, Ubo.FrameBuffer, SceneView);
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
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        std::shared_ptr<rhi::RBindGroup> const BindGroup =
            ensureBloomBindGroup(Src, nullptr, Src, DepthView, Ubo.FrameBuffer, Src);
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
        std::shared_ptr<rhi::RImageView> const SceneView = B.TaaOutputUsed
                                                               ? TaaOutputView
                                                               : Ctx.view(B.SceneColor);
        // Bloom 关闭: binding1 绑场景色自身 + Strength=0 → 直通。
        std::shared_ptr<rhi::RImageView> const BloomView = B.BloomEnabled ? Ctx.view(B.BloomA) : SceneView;
        // #10 SSAO: 禁用时 AO 绑场景色自身 + AoStrength=0(直通)。
        std::shared_ptr<rhi::RImageView> const AoView = (B.SsaoEnabled && SsaoBlurView)
                                                           ? SsaoBlurView
                                                           : SceneView;
        std::shared_ptr<rhi::RImageView> const SsrBindView = (B.SsrEnabled && SsrView) ? SsrView : SceneView;
        FrameUboSlot& Ubo = ensureFrameUbo(B.View.FrameSlot);
        std::shared_ptr<rhi::RImageView> const DepthView = Ctx.view(B.Depth);
        std::shared_ptr<rhi::RBindGroup> const BindGroup =
            ensureBloomBindGroup(SceneView, BloomView, AoView, DepthView, Ubo.FrameBuffer, SsrBindView);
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
            float Exposure;
            float ToneMapStrength;
            float AoStrength;
            float SsrStrength;
            float Pad0, Pad1, Pad2;
        };
        CompositePush const Push{
            B.BloomEnabled ? Settings.Post.BloomStrength : 0.0f,
            Settings.PostProcess.Exposure[0],
            Settings.PostProcess.ToneMapParams[0],
            B.SsaoEnabled ? Settings.PostProcess.SsaoParams[1] : 0.0f,
            B.SsrEnabled ? 0.6f : 0.0f,
            0.0f, 0.0f, 0.0f,
        };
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

    // ========================================================================
    // 管线缓存重置(评审修复 2026-12-24: 与 invalidateDeviceResources 共享)
    // ========================================================================
    // 重置全部 ensure*Pipeline 缓存与布局对象 —— 热重载路径只失效管线(保
    // 留帧 ring 缓冲/白图), 设备失效路径在调用本函数后继续清设备级资源。
    // 布局重建后, 引用旧布局的绑定组(每槽位 set0/阴影/cull/cluster + 跨帧
    // set1 缓存 + Bloom 绑定组)全部作废, 一并清空 —— 否则新管线布局与旧
    // 绑定组布局对象不兼容, 校验层报 bind group 不兼容。帧 ring 的缓冲与
    // 映射指针保留(绑定组按需用新布局重建, 无需重建缓冲)。
    void resetPipelineCaches() noexcept
    {
        ScenePipeline.reset();
        DebugPipeline.reset();
        ShadowPipeline.reset();
        DepthPrepassPipeline.reset();
        TransparentPipeline.reset();
        BloomBrightPipeline.reset();
        BloomBlurPipeline.reset();
        CullPipeline.reset();
        ClusterPipeline.reset();
        CompositePipelineCache.clear();
        // H9-1 材质化管线缓存(键 = 着色器名)随缓存整体失效。
        MaterialPipelineCache.clear();
        // W6-2 降雨: 布局/管线/绑定组失效(液滴/参数缓冲为帧 ring 资源,
        // 槽位 fence 退休语义下可保留 —— 内容重新初始化于 ensureRainSlot)。
        RainPipeline.reset();
        RainPipelineLayout.reset();
        RainSet0Layout.reset();
        RainLastSet0.reset();
        for (RainSlot& Slot : RainRing) {
            Slot.Set0.reset();
        }
        Set0Layout.reset();
        PipelineLayout.reset();
        SceneSet1Layout.reset();
        GeometryPipelineLayout.reset();
        CullSet0Layout.reset();
        CullSet1Layout.reset();
        CullPipelineLayout.reset();
        ClusterSet0Layout.reset();
        ClusterSet1Layout.reset();
        ClusterPipelineLayout.reset();
        ShadowSet0Layout.reset();
        ShadowPipelineLayout.reset();
        BloomSet0Layout.reset();
        BloomPipelineLayout.reset();
        // H9 材质接线: 材质集合布局与默认材质绑定组随管线缓存一并失效
        // (布局对象作废; 纹理/UBO 资源保留, ensure* 懒重建)。
        MaterialSet2Layout.reset();
        DefaultMaterialGroup.reset();
        // #9 IBL: compute 布局/管线失效(资源保留, 由 invalidateDeviceResources 清)。
        IblComputeLayout.reset();
        IblComputePipelineLayout.reset();
        BrdfLutPipeline.reset();
        EnvCubemapPipeline.reset();
        BrdfLutComputeGroup.reset();
        EnvComputeGroup.reset();
        // #10 后处理: SSAO/TAA 布局/管线失效。
        SsaoLayout.reset();
        SsaoPipelineLayout.reset();
        SsaoPipeline.reset();
        SsaoBlurLayout.reset();
        SsaoBlurPipelineLayout.reset();
        SsaoBlurPipeline.reset();
        TaaLayout.reset();
        TaaPipelineLayout.reset();
        TaaPipeline.reset();
        SsrLayout.reset();
        SsrPipelineLayout.reset();
        SsrPipeline.reset();
        DepthSampler.reset();
        // 绑定组缓存(布局对象已作废; 缓冲/映射保留, 由 ensure* 懒重建)。
        BloomBindGroups.clear();
        CullSet1Groups.clear();
        ClusterSet1Groups.clear();
        GeometrySet1Groups.clear();
        for (FrameUboSlot& Slot : FrameUboRing) {
            Slot.BindGroup.reset();
            Slot.BindGroupShadowViewKey = ~0ull;
            Slot.ShadowBindGroup.reset();
            Slot.CullSet0Group.reset();
            Slot.ClusterSet0Group.reset();
            Slot.CaptureBindGroup.reset();   // #13 捕获面组引用旧布局
        }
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
    B.CascadeCount = 0;
    B.CsmViewProj = {};
    B.CascadeSplits = {};
    B.ShadowCellSize = 0;
    B.SsaoEnabled = Impl->Settings.Post.SSAO;
    B.TaaEnabled = Impl->Settings.Post.TAA;
    B.SsrEnabled = Impl->Settings.Post.SSR;
    B.PostSync = rdg::ResourceId{rdg::InvalidId};
    B.TaaOutputUsed = false;
    B.TaaReadHistory = nullptr;
    B.TaaWriteHistory = nullptr;
    B.ProbeCaptureRT = rdg::ResourceId{rdg::InvalidId};
    B.ProbeCaptureDepth = rdg::ResourceId{rdg::InvalidId};
    B.ShadowMapSize = std::max(1u, Impl->Settings.ShadowMapSize);
    B.SceneColor = rdg::ResourceId{rdg::InvalidId};
    B.Depth = rdg::ResourceId{rdg::InvalidId};
    B.ShadowMap = rdg::ResourceId{rdg::InvalidId};
    B.BloomA = rdg::ResourceId{rdg::InvalidId};
    B.BloomB = rdg::ResourceId{rdg::InvalidId};
    B.WhiteUploadSync = rdg::ResourceId{rdg::InvalidId};
    B.Instances.clear();
    B.MaterializedInstances.clear();
    B.TransparentSorted.clear();
    B.InstanceCount = 0;
    B.FullInstanceCount = 0;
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

    // ---- 白图上传同步 token(评审修复 2026-12-24): 16B 瞬态缓冲, 仅承载
    //      RDG 依赖边 —— WhiteUploadPass 声明 write(CopyDst)、采样白图的
    //      geometry pass 声明 read(CopyDst), 使"上传先于采样"成为显式拓扑
    //      依赖, 不再依赖"声明序 + Kahn 稳定序"的隐式约定(见 declareWhite
    //      Upload/declareGeometry)。执行回调不触碰该缓冲, 执行器自动插入
    //      的缓冲屏障(Undefined→CopyDst, srcAccess=0)为无害空屏障; 稳态帧
    //      无访问 → 不材质化、零开销。
    {
        rdg::BufferDesc SyncDesc;
        SyncDesc.Size = 16;
        SyncDesc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage)
            | rhi::EBufferUsage_t::TransferDst;
        SyncDesc.Transient = true;
        SyncDesc.Name = "white_upload_sync";
        B.WhiteUploadSync = Graph.createBuffer(SyncDesc);
    }

    // ---- 场景色(HDR 瞬态, 几何/调试 → Bloom → composite 的中间载体) ----
    rdg::TextureDesc SceneColorDesc;
    SceneColorDesc.Format = rhi::EFormat::RGBA16_Float;
    SceneColorDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target) | rhi::EImageUsage_t::Sampled;
    SceneColorDesc.Width = View.Width;
    SceneColorDesc.Height = View.Height;
    SceneColorDesc.Transient = true;
    SceneColorDesc.Name = "scene_color";
    B.SceneColor = Graph.createTexture(SceneColorDesc);

    // ---- 深度(瞬态, 几何/调试/SSAO/TAA 使用; SSAO/TAA 采样 → 必须携带
    //      Sampled 位, 否则采样视图非法(无校验层下读到垃圾深度)) ----
    rdg::TextureDesc DepthDesc;
    DepthDesc.Format = rhi::EFormat::D32_Float;
    DepthDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::DepthStencil)
        | rhi::EImageUsage_t::Sampled;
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

        // #7 CSM: 级联数取灯光 Shadow.Cascades(钳 1..4, 吸附 1/2/4), 图集
        // 网格 1×1 / 2×1 / 2×2, 单元格 = ShadowMapSize / 网格边长。
        scene::LightComponent const& ShadowLight = Scene.lights()[ShadowLightIndex];
        uint32_t Cascades = std::clamp(ShadowLight.Shadow.Cascades, 1u, 4u);
        if (Cascades == 3u) {
            Cascades = 4u;   // 图集布局仅支持 1/2/4
        }
        B.CascadeCount = Cascades;
        B.ShadowCellSize = std::max(2u, B.ShadowMapSize / (Cascades >= 2 ? 2u : 1u));
        // 级联切片(实用对数混合, λ = CascadeSplitLambda)。
        float const Lambda = std::clamp(ShadowLight.Shadow.CascadeSplitLambda, 0.0f, 1.0f);
        float const NearZ = std::max(View.Camera.Near, 0.01f);
        float const FarZ = std::max(View.Camera.Far, NearZ + 0.1f);
        float const Ratio = FarZ / NearZ;
        float const Aspect = View.Height > 0
                                 ? static_cast<float>(View.Width) / static_cast<float>(View.Height)
                                 : 1.0f;
        for (uint32_t C = 0; C < Cascades; ++C) {
            float const Frac = static_cast<float>(C + 1) / static_cast<float>(Cascades);
            float const Uniform = NearZ + (FarZ - NearZ) * Frac;
            float const Log = NearZ * std::pow(Ratio, Frac);
            B.CascadeSplits[C] = (C + 1 < Cascades) ? std::lerp(Uniform, Log, Lambda) : FarZ;
            float const SplitNear = (C == 0) ? NearZ : B.CascadeSplits[C - 1];
            float const SplitFar = (C + 1 < Cascades) ? B.CascadeSplits[C] : FarZ;
            infra::Mat4f const Vp = Impl->computeCascadeLightViewProj(
                View.Camera, Aspect, ShadowLight.Direction, SplitNear, SplitFar);
            storeMat4ColumnMajor(Vp, B.CsmViewProj[C]);
        }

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
    //      灯光/CSM 矩阵必须在执行前就位; 每帧槽位映射指针直接 CPU 写入。 ----
    auto& Ubo = Impl->ensureFrameUbo(View.FrameSlot);
    if (Ubo.FrameMapped) {
        Impl->writePerFrameUniforms(View, Scene, Ubo.FrameMapped);
    }
    if (Ubo.LightsMapped) {
        Impl->writeLightsUniforms(Scene, Ubo.LightsMapped);
    }
    if (Ubo.CsmMapped) {
        Impl->writeCsmUniforms(Ubo.CsmMapped);
    }

    // ---- #9 IBL: 懒建环境/BRDF 资源与兜底(启动帧 startup pass 生成) ----
    Impl->ensureEnvResources(Scene);
    Impl->ensureBrdfLutResources();
    Impl->ensureIblDefaults();
    // 默认材质纹理(白/法线/ORM)在声明前就绪: 上传 pass 才排在本帧几何之前
    // (否则首次采样时布局仍为 UNDEFINED, 校验层报 imageLayout 错误)。
    Impl->ensureDefaultMaterialResources();

    // ---- B2: 实例拍平 + 实例 SSBO 填充(构建期写入, 执行回调只读) ----
    // 相机前向(#3 透明排序的视深轴; W4 相机取自帧视图)。
    infra::Vec3f const CamForward =
        (View.Camera.LookAt - View.Camera.Position).normalized(infra::Vec3f{0.0f, 0.0f, -1.0f});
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
        Inst.Material = Mesh.Material;        // H9: 材质句柄(无效 = 默认材质路径)
        Inst.Transparent = Mesh.Transparent;  // #3 透明 pass 分流
        if (Mesh.Transparent) {
            infra::AABB const WorldBounds = Gpu->Bounds.transformed(Mesh.LocalToWorld.toMatrix());
            Inst.ViewDepth = (WorldBounds.center() - View.Camera.Position).dot(CamForward);
        }
        B.Instances.push_back(Inst);
    }
    B.InstanceCount = static_cast<uint32_t>(B.Instances.size());
    B.FullInstanceCount = B.InstanceCount;   // 钳制前全量(评审修复 2026-12-24: 兜底直绘用)
    // H9 材质接线: 材质化实例按材质句柄排序(几何 pass 按材质分组切换 set2)。
    for (uint32_t I = 0; I < B.Instances.size(); ++I) {
        if (B.Instances[I].Material.isValid()) {
            B.MaterializedInstances.push_back(I);
        }
    }
    std::stable_sort(B.MaterializedInstances.begin(), B.MaterializedInstances.end(),
                     [&B](uint32_t A, uint32_t C) {
                         return B.Instances[A].Material < B.Instances[C].Material;
                     });
    // #3 透明: 收集透明实例并按视深后→前排序(远者先画)。
    for (uint32_t I = 0; I < B.Instances.size(); ++I) {
        if (B.Instances[I].Transparent) {
            B.TransparentSorted.push_back(I);
        }
    }
    std::stable_sort(B.TransparentSorted.begin(), B.TransparentSorted.end(),
                     [&B](uint32_t A, uint32_t C) {
                         return B.Instances[A].ViewDepth > B.Instances[C].ViewDepth;
                     });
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
                // H9/#3: z = 跳过 GPU 剔除(材质化/透明实例走 CPU 直绘路径,
                // cull.comp 据此排除); 否则会被间接路径重复绘制。
                uint32_t const SkipCull = (Mesh.Material.isValid() || Mesh.Transparent) ? 1u : 0u;
                Out->Misc = {Mesh.Mesh.Index, Mesh.CastShadow ? 1u : 0u, SkipCull, 0u};
                ++Out;
            }
        }
    }

    // ---- GPU 剔除实例数上限(评审修复): SSBO 已按全量实例写入; 此后把
    //      cull/dispatch/readback 消费口径钳到 MaxGpuCullInstances —— DrawArgs
    //      按固定上限分配, 实例数不再参与构图哈希(每帧重编/材质化击穿根因
    //      同模式)。评审修复(2026-12-24): 超出上限的索引网格实例由
    //      recordGeometry 的 CPU 直绘兜底(firstInstance = SSBO 槽, 无剔除)
    //      照常绘制, 不再整帧静默丢失; 非索引实例本就走 CPU 直绘, 不受影响;
    //      CullClearFailed 时跳过兜底(保留既有安全语义)。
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

    // ---- #10 后处理: 设备纹理(SSAO/TAA 输出, 手工屏障)+ 排序 token ----
    {
        rdg::BufferDesc SyncDesc;
        SyncDesc.Size = 16;
        SyncDesc.Usage = infra::Flags<rhi::EBufferUsage_t>(rhi::EBufferUsage_t::Storage)
            | rhi::EBufferUsage_t::TransferDst;
        SyncDesc.Transient = true;
        SyncDesc.Name = "post_sync";
        B.PostSync = Graph.createBuffer(SyncDesc);
    }
    if (B.SsaoEnabled) {
        Impl->ensureSsaoDeviceResources(View.Width, View.Height);
    }
    if (B.SsrEnabled) {
        Impl->ensureSsrDeviceResources(View.Width, View.Height);
    }
    if (B.TaaEnabled) {
        Impl->ensureTaaOutputDevice(View.Width, View.Height);
        Impl->ensureTaaHistory(View.Width, View.Height);
        B.TaaReadHistory = Impl->TaaHistoryViews[Impl->TaaHistoryParity];
        B.TaaWriteHistory = Impl->TaaHistoryViews[Impl->TaaHistoryParity ^ 1];
        // 历史 ping-pong 换向(下一帧 build 生效)。
        Impl->TaaHistoryParity ^= 1;
    }
    B.TaaOutputUsed = B.TaaEnabled && Impl->TaaOutputView != nullptr;

    // #13 探头 UBO 写入(帧 UBO 写入段之后、pass 声明之前)。
    if (Ubo.ProbeMapped) {
        Impl->writeProbesUniforms(Scene, Ubo.ProbeMapped);
    }

    // ---- #13 反射探头捕获子图(每探头 6 面; 声明在主 pass 注册表之前 → 拓扑
    //      序在前, 主帧几何采样探头数组时内容已就绪) ----
    if (!Scene.probes().empty() && Impl->ensureProbeArrayResources(Scene)) {
        rdg::TextureDesc CapDesc;
        CapDesc.Format = rhi::EFormat::RGBA16_Float;
        CapDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target)
            | rhi::EImageUsage_t::TransferSrc;
        CapDesc.Width = Impl->ProbeCaptureSize;
        CapDesc.Height = Impl->ProbeCaptureSize;
        CapDesc.Transient = true;
        CapDesc.Name = "probe_capture_rt";
        B.ProbeCaptureRT = Graph.createTexture(CapDesc);

        rdg::TextureDesc CapDepthDesc;
        CapDepthDesc.Format = rhi::EFormat::D32_Float;
        CapDepthDesc.Usage = infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::DepthStencil);
        CapDepthDesc.Width = Impl->ProbeCaptureSize;
        CapDepthDesc.Height = Impl->ProbeCaptureSize;
        CapDepthDesc.Transient = true;
        CapDepthDesc.Name = "probe_capture_depth";
        B.ProbeCaptureDepth = Graph.createTexture(CapDepthDesc);

        uint32_t const ProbeCount =
            static_cast<uint32_t>(std::min<size_t>(Scene.probes().size(), MaxSceneProbes));
        for (uint32_t P = 0; P < ProbeCount; ++P) {
            for (uint32_t F = 0; F < 6; ++F) {
                rdg::DepthTargetDesc CapDepth;
                CapDepth.Resource = B.ProbeCaptureDepth;
                CapDepth.ReadOnly = false;
                CapDepth.Load = rhi::ELoadOp::Clear;
                CapDepth.Store = rhi::EStoreOp::Store;
                CapDepth.Clear = rhi::ClearDepthStencilValue{1.0f, 0};
                std::array<rdg::RenderTargetDesc, 0> const NoColors{};
                [[maybe_unused]] rdg::PassId const PrepassId = Graph.addRenderPass(
                    "probe_cap_prepass", NoColors, CapDepth,
                    [this, P, F](rdg::PassContext& Ctx) { Impl->recordProbeCapturePrepass(Ctx, P, F); });

                std::array<rdg::RenderTargetDesc, 1> const CapColors{
                    rdg::RenderTargetDesc{B.ProbeCaptureRT, rhi::ELoadOp::Clear,
                                          rhi::EStoreOp::Store,
                                          rhi::ClearColorValue{0.02f, 0.02f, 0.03f, 1.0f}},
                };
                rdg::DepthTargetDesc CapDepthLoad;
                CapDepthLoad.Resource = B.ProbeCaptureDepth;
                CapDepthLoad.ReadOnly = false;
                CapDepthLoad.Load = rhi::ELoadOp::Load;
                CapDepthLoad.Store = rhi::EStoreOp::DontCare;
                [[maybe_unused]] rdg::PassId const GeomId = Graph.addRenderPass(
                    "probe_cap_geometry", CapColors, CapDepthLoad,
                    [this, P, F](rdg::PassContext& Ctx) { Impl->recordProbeCaptureGeometry(Ctx, P, F); });

                Graph.read(B.ProbeCaptureRT, rdg::ERdgState::CopySrc);
                [[maybe_unused]] rdg::PassId const CopyId = Graph.addCopyPass(
                    "probe_cap_copy", [this, P, F](rdg::PassContext& Ctx) { Impl->recordProbeCaptureCopy(Ctx, P, F); });
            }
        }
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
    // 管线/布局/绑定组缓存重置(评审修复 2026-12-24: 抽出共享函数, 热重载
    // 路径复用); 随后清设备级资源。
    Impl->resetPipelineCaches();
    // W6-2 降雨: 液滴/参数缓冲随设备失效一并作废(下一帧按需重建)。
    Impl->RainRing.clear();
    Impl->BloomLinearSampler.reset();
    Impl->ShadowWhiteImage.reset();
    Impl->ShadowWhiteView.reset();
    Impl->ShadowCompareSampler.reset();
    // 评审修复: 白图 staging 随设备失效一并作废(此前漏清 —— 新设备上挂起
    // 标记残留 false, 白图永不重传, 阴影禁用路径采样未定义深度)。
    Impl->ShadowWhiteStaging.reset();
    Impl->WhiteUploadPending = false;
    // H9 材质接线: 默认材质设备资源随设备失效一并作废(纹理/视图/UBO 由
    // ensureDefaultMaterialResources 在新设备上懒重建; 挂起上传清空)。
    Impl->DefaultAlbedo.reset();
    Impl->DefaultAlbedoView.reset();
    Impl->DefaultNormal.reset();
    Impl->DefaultNormalView.reset();
    Impl->DefaultOrm.reset();
    Impl->DefaultOrmView.reset();
    Impl->DefaultMaterialUbo.reset();
    Impl->DefaultMaterialSampler.reset();
    Impl->PendingDefaultUploads.clear();
    // #9 IBL: 环境/BRDF 设备资源随设备失效一并作废(ensure* 在新设备懒重建
    // 并重新挂起启动帧生成)。
    Impl->BrdfLutImage.reset();
    Impl->BrdfLutView.reset();
    Impl->BrdfLutPending = false;
    Impl->EnvCubeImage.reset();
    Impl->EnvCubeView.reset();
    Impl->EnvSampleView.reset();
    Impl->EnvPending = false;
    Impl->IblSampler.reset();
    Impl->DefaultEnvCube.reset();
    Impl->DefaultEnvCubeView.reset();
    Impl->DefaultLut.reset();
    Impl->DefaultLutView.reset();
    // #10 TAA 历史随设备失效清空(ensureTaaHistory 懒重建)。
    Impl->TaaHistoryImages = {};
    Impl->TaaHistoryViews = {};
    Impl->TaaHistoryValid = {false, false};
    Impl->TaaHistoryParity = 0;
    Impl->PrevViewProj = {};
    Impl->PrevJitterX = 0.0f;
    Impl->PrevJitterY = 0.0f;
    // #10 SSAO/TAA 输出设备纹理随设备失效清空(懒重建)。
    Impl->SsaoImage.reset();
    Impl->SsaoView.reset();
    Impl->SsaoBlurImage.reset();
    Impl->SsaoBlurView.reset();
    Impl->SsaoWidth = 0;
    Impl->SsaoHeight = 0;
    Impl->TaaOutputImage.reset();
    Impl->TaaOutputView.reset();
    Impl->TaaOutputWidth = 0;
    Impl->TaaOutputHeight = 0;
    // #12 SSR 输出纹理随设备失效清空(懒重建)。
    Impl->SsrImage.reset();
    Impl->SsrView.reset();
    Impl->SsrWidth = 0;
    Impl->SsrHeight = 0;
    // #13 探头数组随设备失效清空(懒重建)。
    Impl->ProbeArrayImage.reset();
    Impl->ProbeArrayView.reset();
    Impl->ProbeLayerCount = 0;
    Impl->FrameUboRing.clear();
    Impl->DebugVbRing.clear();
    Impl->InstanceSsbRing.clear();
    Impl->CountReadbackRing.clear();
}

void SceneRenderGraph::invalidatePipelines() noexcept
{
    // 评审修复(2026-12-24): 着色器热重载后管线失效 —— pollHotReload 已
    // 替换 ShaderLibrary 中的模块, 但 ensure*Pipeline 缓存与布局仍引用旧
    // 模块; 全部重置后下一帧按需用新模块重建。仅渲染线程调用(recordFrame
    // 帧首), 与录制串行; 不触碰帧 ring 缓冲/白图等设备级资源(绑定组缓存
    // 一并清空, 帧 ring 的缓冲与映射保留, ensure* 用新布局懒重建)。
    Impl->resetPipelineCaches();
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
