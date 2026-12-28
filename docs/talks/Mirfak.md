我们现在需要优化 Mirfak 渲染器的对外使用接口, 对于不同的物体, 例如水体, 大气, 毛发, 固体, 人体等等, 外部可以通过CRTP mixin 的方式获取和渲染线程数据通信的能力, 注意这些 mixin 不一定和渲染器在同一个线程上运行. 所以一个完整的流程是, 外部(也就是游戏线程) 会生成一个渲染命令 `IRenderCommand`, 这个渲染命令中, 其继承了 `IRenderCommand`, 他们会推入渲染命令队列. 而生成 `IRenderCommand` 的能力只有 `IRenderProxy` 才有, 所以外部对象需要继承 `IRenderProxy`. 但是真正启动渲染线程渲染的命令只有在 `ViewFamilyProxy` 中构建完相机视口渲染命令时, 即 `DrawRenderViewCmd` 其使用静态派发的方式, 应该支持以下命令:
```cpp
struct RenderViewId { uint32_t Value{~0u}; bool isValid() const { return Value != ~0u; } };
struct RenderViewFamilyId;

// 渲染命令根接口：GameThread 产出, 跨线程投递
class IRenderCommand {
public:
    virtual ~IRenderCommand() = default;                       // 无资源、无析构副作用(竞技场整体回收安全)
    virtual void dispatch(IRenderQueueVisitor& visitor) = 0;   // 命令选择访问者重载(双分发)
    RenderViewId TargetViewId{};       // 有效 = 定向该视图; 无效 = 广播(渲染线程按 Bounds 逐视图剔除)
    uint8_t      VisibilityMask{0xFF}; // 广播路径下与视图掩码求交(多视图正确性字段, v2 补)
    uint64_t     SortKey{0};           // 视图无关键; 不透明=(RenderGroup|PSO|Mesh|Mat), 阴影=(Light|Cascade)
    AABB         Bounds{};             // 世界包围盒: 逐视图剔除的依据
    uint32_t     Flags{0};             // bit0=bDepthPrepass, bit1=bStatic(增量渲染口子, 见 §5)
};

// 不透明 / Alpha 测试: 送入 DepthPrepass(可选) + GBuffer/Base 队列
class OpaqueRenderCmd : public IRenderCommand {
public: void dispatch(IRenderQueueVisitor& v) override { v.visit(*this); }
    MeshHandle Mesh; MaterialInstanceHandle Material; uint32_t IndexCount{0};
};
// 半透明: 送入透明队列; 混合状态 + 每视图距离排序(入队时算)
class TranslucentRenderCmd : public IRenderCommand {
public: void dispatch(IRenderQueueVisitor& v) override { v.visit(*this); }
    MeshHandle Mesh; MaterialInstanceHandle Material; uint32_t IndexCount{0}; uint16_t BlendId{0};
};
// 投射阴影: 送入阴影队列; 级联位由阴影路由按 Bounds 与级联视锥求交填写
class ShadowRenderCmd : public IRenderCommand {
public: void dispatch(IRenderQueueVisitor& v) override { v.visit(*this); }
    MeshHandle Mesh; MaterialInstanceHandle ShadowVariant; uint32_t LightIndex{0}; uint32_t Cascade{0};
};
class SkyBoxRenderCmd : public IRenderCommand { /* MaterialInstanceHandle SkyVariant */ };
class VolumeRenderCmd : public IRenderCommand { /* MaterialInstanceHandle + float Params[4] */ };
class MotionVectorRenderCmd : public IRenderCommand { /* MeshHandle + IndexCount */ };
class ParticleRenderCmd : public IRenderCommand { /* EmitterIndex + InstanceCount */ };
class DebugPrimitiveRenderCmd : public IRenderCommand { /* LineOffset/LineCount/ColorAbgr(数据在调试线缓冲) */ };
class UIRenderCmd : public IRenderCommand { /* BatchIndex; 注: UI 主通道仍是 UISubmission, 本命令仅视图内嵌覆盖 */ };
class MeshTaskRenderCmd : public IRenderCommand { /* TaskOffset/TaskCount/Material */ };
class DispatchComputeCmd : public IRenderCommand { /* PipelineIndex/GroupX/Y/Z; 视图无关, 不进任何视图队列 */ };
class RaysTracingRenderCmd : public IRenderCommand { /* TlasIndex/PipelineIndex/SbtIndex; 视图无关 */ };

// 访问者: 全部 visit 重载(新增命令类型 = 加一个纯虚, 编译器强制所有访问者补齐)
class IRenderQueueVisitor {
public:
    virtual ~IRenderQueueVisitor() = default;
    virtual void visit(OpaqueRenderCmd&) = 0;
    virtual void visit(TranslucentRenderCmd&) = 0;
    virtual void visit(ShadowRenderCmd&) = 0;
    virtual void visit(SkyBoxRenderCmd&) = 0;
    virtual void visit(VolumeRenderCmd&) = 0;
    virtual void visit(MotionVectorRenderCmd&) = 0;
    virtual void visit(ParticleRenderCmd&) = 0;
    virtual void visit(DebugPrimitiveRenderCmd&) = 0;
    virtual void visit(UIRenderCmd&) = 0;
    virtual void visit(MeshTaskRenderCmd&) = 0;
    virtual void visit(DispatchComputeCmd&) = 0;
    virtual void visit(RaysTracingRenderCmd&) = 0;
};
```

外部使用 Proxy 的格式为 Mixin 的方式:
```cpp
class MyObject : public RenderProxyMixin<MyObject> {};
```
这里的 RenderProxyMixin 只是一个代称, 实际上其是一个 RenderProxyMixin 集合, 内置了多种 ProxyMixin
```cpp
enum class EProxyCapability : uint64_t {
    OpaqueDraw   = 1ULL<<0, 
    Translucent  = 1ULL<<1, 
    ShadowCaster = 1ULL<<2,
    Volume       = 1ULL<<3, 
    MotionVector = 1ULL<<4, 
    Sky          = 1ULL<<5, 
    Debug        = 1ULL<<6, 
    // ...
};

struct EmitContext { 
    RenderViewId View{}; 
    uint64_t FrameNumber{0}; 
    float TimeSeconds{0}; 
    float DeltaSeconds{0}; 
};

template<typename T>
concept renderable = requires(T Object) {
    { /* ... */ } -> /* ... */;
    { /* ... */ } -> /* ... */;
};

class IRenderProxy {
public:
    virtual ~IRenderProxy() = default;
    virtual AABB   getWorldBounds() const = 0;     // 各 Mixin 共用, 派生类实现一次
    virtual bool   isVisible() const { return true; }   // false = 本帧整对象不发射
    virtual uint64_t getCapabilities() const = 0;  // 聚合自动推导
    virtual void   submit(CommandSink& sink, EmitContext const& ctx) const = 0;
};

template <typename D, uint64_t CapBit>
struct ProxyCapabilityBase {
    static constexpr uint64_t kCapability = CapBit;
    static_assert((CapBit & (CapBit - 1)) == 0, "能力位必须互斥");
    D const& self() const { return *static_cast<D const*>(this); }
};

template <typename D>
struct TranslucentProxyMixin : ProxyCapabilityBase<D, (uint64_t)EProxyCapability::Translucent>
    requires HasSurfaceData<D> {
    void emit(CommandSink& sink, EmitContext const& ctx) const {
        auto const& d = this->self();
        auto& cmd = sink.push<TranslucentRenderCmd>();
        cmd.TargetViewId = ctx.View;              // 通常无效 = 广播
        cmd.Mesh = d.getSurfaceMesh();
        cmd.Material = d.getSurfaceMaterial();
        cmd.IndexCount = d.getIndexCount();
        cmd.Bounds = d.getWorldBounds();
        cmd.BlendId = d.getBlendId();
    }
};

// 每个内置 Mixin: requires 约束数据访问器 + emit 生成自己的命令
template <typename D>
concept surface = requires(D const& d) {
    { d.getWorldBounds() }     -> std::same_as<AABB>;
    { d.getSurfaceMesh() }     -> std::same_as<MeshHandle>;
    { d.getSurfaceMaterial() } -> std::same_as<MaterialInstanceHandle>;
    { d.getIndexCount() }      -> std::same_as<uint32_t>;
};

template <typename D, typename... Mixins>
class RenderProxy : public IRenderProxy, public Mixins... {
public:
    static constexpr uint64_t CapabilityMask = (0ULL | ... | Mixins::kCapability);
    uint64_t getCapabilities() const final { return CapabilityMask; }
    void submit(CommandSink& sink, EmitContext const& ctx) const final {
        (static_cast<Mixins const&>(*this).emit(sink, ctx), ...);  // 按声明序, 全部驱动
    }
};
```
调用者使用时:
```cpp
class Water : public RenderProxy<Water,
    TranslucentProxyMixin<Water>,     // 契约: getWorldBounds + getSurfaceMesh/Material + getIndexCount
    VolumeProxyMixin<Water>,          // 契约: getWorldBounds + getVolumeMaterial
    ShadowCasterProxyMixin<Water>>    // 契约: getWorldBounds + getShadowVariant
{
public:
    AABB getWorldBounds() const override;                 // 三 Mixin 共用, 一处实现
    MaterialInstanceHandle getSurfaceMaterial() const;
    MaterialInstanceHandle getVolumeMaterial() const;
    MaterialInstanceHandle getShadowVariant() const;
    MeshHandle getSurfaceMesh() const;
    uint32_t getIndexCount() const;
    void tickWave(float dt);            // 所有者线程更新参数; 下一帧 emit 时快照进命令
};
```

由于使用的是 ProxyMixin 的模式, 所以从语义上不能像UE一样移交 Proxy 对象的所有权, 而且渲染器必须假设有若干线程都需要执行渲染操作, 所以 RenderCmd 需要在各个线程中被写入, 最后在所有线程都写完之后, 由主线程统一收集并提交 (主线程 `doEndFamily()` 等所有生产者 flush 完再提交；迟到的发射自然落到下一帧). 命令本体在帧槽竞技场里分配(placement-new), 包只持指针；竞技场内存随包 move 进槽位, `FramePacket` 是命令内存的唯一所有者
```cpp
class FrameCommandArena {              // bump 分配器, 对齐分配; 槽位退役时 reset
public:
    void* allocate(size_t bytes);
    void  reset();                     // 命令无析构副作用  ->  整体回收, 无单条 delete
};

class CommandSink {                    // 每生产者线程一个: 指向自己的子竞技场 + 缓冲
public:
    template <typename TCmd, typename... Args>
    TCmd& push(Args&&... args) {
        TCmd* cmd = new (arena->allocate(sizeof(TCmd))) TCmd(std::forward<Args>(args)...);
        buffer.push_back(cmd);
        return *cmd;
    }
private:
    FrameCommandArena* arena;
    std::vector<IRenderCommand*>* buffer;   // 每线程私有, 零共享写
};

class FrameAssembler {                 // 帧组装: 多生产者合并点(见 §9 doEndFamily)
public:
    void beginFrame(uint64_t frameNumber);
    CommandSink acquireSink(uint32_t threadId);
    void markFlushed(uint32_t threadId);          // 生产者完成本帧发射
    void endFamily(RenderViewFamily&& views);     // 等全部生产者  ->  合并  ->  FramePacket  ->  submitFrame
};
```


Q2: 提交的东西最后到底什么?
A:
```cpp
// 信封: 现有类, 只改成员 —— 这是经过三槽位环、被 recordFrame 消费的唯一类
struct FramePacket
{
    render::RenderViewFamily Family;        // 新增: 本帧全部渲染载荷(替代原 SceneSubmission)
    ui::UISubmission         Ui;            // 保留: UI 仍走自己的通道(W1 投资不动)
    RenderSettings           SettingsSnapshot; // 保留
    uint64_t                 FrameNumber{0};
    float TimeSeconds{0.0f}, DeltaSeconds{0.0f}; // 保留
};

// 载荷: 游戏线程组装、渲染线程独占消费
struct RenderViewFamily
{
    std::vector<RenderView>      Views;                 // 视图族(主视图 + SceneCapture...)
    std::vector<IRenderCommand*> Commands;         // 合并后的命令指针列表(多生产者缓冲合并产物)
    std::vector<LightComponent>  Lights;      // 帧级灯光列表(ShadowRenderCmd 以 LightIndex 引用)
    // 帧级数据: 灯光列表 / 大气雾参数 / 后处理设置 / ViewFamily Hook 列表
    // (Scene 描述层  ->  内置 SnapshotEmitter 转成命令和这些字段, 离线/编辑器同路径)
};

// 视图: 每视图一套固定队列集 + 剔除上下文
struct RenderView {
    RenderViewId Id;
    uint32_t Width{0}, Height{0};
    uint8_t  VisibilityMask{0xFF};
    scene::CameraComponent Camera;
    Frustum   Frustum;                       // doEndFamily 时按相机+宽高比构建
    std::array<std::unique_ptr<IRenderQueue>, (size_t)RenderQueueTag::Count> Queues;
    // 多视图剔除入口(§7): TargetViewId 定向 / 掩码求交 / 视锥求交
    bool test(IRenderCommand const& cmd) const noexcept {
        if (cmd.TargetViewId.isValid() && cmd.TargetViewId != Id) return false;
        if ((cmd.VisibilityMask & VisibilityMask) == 0) return false;
        return Frustum.intersects(cmd.Bounds);
    }
};
```
所有权/生命周期契约: 命令内存 = 包内竞技(包析构即回收); 队列内 `IRenderCommand const*` 仅帧内借用, 帧末 `reset()` 清空, 禁止跨帧保留；命令引用的网格/材质/纹理在 MeshRegistry/MaterialLibrary(渲染线程独占), 与包无关. 三槽位环现有 WriteIndex/ReadIndex 记账已保证渲染线程读完前槽位不被重写——竞技场复用窗口天然安全, 无需新增 fence


关于灯光的更新路径, 也应该 Proxy 化:
1. 帧级列表: 
主线程: begin()  ->  addView()  ->  写入 Lights[](LightComponent 拷贝)  ->  doEndFamily()
阴影命令: ShadowRenderCmd { LightId, Mesh, ShadowVariant, Bounds }
渲染线程: 帧首构建 LightId  ->  Index 映射  ->  Shadow 队列按 (LightIndex, Cascade) 分组
         ->  ShadowPass 遍历灯光列表  ->  逐灯绘制其阴影队列子集

2. Proxy 化: 灯光是带 Mixin 的对象, 灯光数据本身以 LightRenderCmd 进入命令流, 渲染线程先从命令流收集灯光, 构建列表, 再处理阴影命令(两遍解析)
灯光对象: class PointLight : RenderProxy<PointLight, LightCasterProxyMixin<PointLight>>
          ->  emit: LightRenderCmd { LightId, LightDesc(类型/颜色/强度/ShadowDesc), 位置/朝向 }
渲染线程: 第 1 遍: 收集全部 LightRenderCmd  ->  构建灯光列表(按 LightId 定序)
        第 2 遍: ShadowRenderCmd 路由, 用已建映射解析 LightId  ->  Index


Q: 怎么支持增量渲染?
A: 
- 对于静态物体 (`IsStatic == true`) 的其情况默认使用缓存机制(ProxyId, Generation, ViewId).
```cpp
class StaticCommandCache {
    struct Entry { uint32_t Generation; uint32_t ArenaBlock; };  // ArenaBlock = 命令指针数组所在块
    HashMap<uint64_t /*ProxyId.Value*/, Entry> Cache;
    // 帧首应用控制列表(见下) -> 帧内消费 -> 帧尾延迟回收队列
};
```
命令带 `IsStatic` 查缓存：Generation 相同 -> 用缓存中的命令指针数组(跳过本帧发射来的这条); 不同/无 -> 把本帧发射来的命令整块归档(move 竞技场块所有权进持久竞技场, 替换旧块)
控制列表(帧包内的极薄增量，主线程 `doEndFamily` 时写入，渲染线程帧首先于命令合并应用):
```cpp
struct StaticControlList {
    std::vector<ProxyId> Invalidate;   // Generation 已推进: 下帧重新归档
    std::vector<ProxyId> Unregister;   // 移除缓存条目(对象销毁/退出场景)
};
```

- 动态物体默认逐帧发射
- 对于粒子, 特效的情况实际上可以做渲染分配来均摊渲染压力.

对于不同的 Proxy 对应的不同的渲染队列, 因为对于不同的物体其渲染顺序是应该被严格控制的. 所以 Proxy 和 `IRenderQueue` 之间的对应关系应该是 N:M 的, 因为有的 Proxy 会共用同一个 `IRenderQueue` (在渲染层面是不需要区分顺序先后的). 例如: 静态网格, 半透明, 体积介质等其渲染顺序应该被规定. 这仅是针对一个 `RenderView` 的, 每一个 `RenderView` 中都有这么一套渲染队列. (这里的渲染队列本质上只是一个缓冲区, 真正决定最后 `IRHICmd` 生成的应该是 RDG compile 的结果).
渲染队列可能支持一下队列:
```cpp
class IRenderQueue
{
public:
    virtual ~IRenderQueue() = default;
    // 入队一条命令(渲染线程内调用)
    virtual void enqueue(IRenderCommand* cmd, RenderView const& view) = 0; // 渲染线程内调用; 视图相关排序元数据在此计算
    // 本帧收集完成, 执行队列内排序
    virtual void sort() = 0;
    // 清空缓冲, 回收资源（帧结束后）
    virtual void reset() = 0;
    // 队列标签, 用于编排顺序
    virtual RenderQueueTag getTag() const = 0;
};

enum class RenderQueueTag : uint16_t {
    DepthPrepass,
    Shadow,
    GBuffer, // GBuffer 队列 = 延迟渲染下替代 OpaqueBase
    OpaqueBase,
    SkyBox,
    Translucent,
    Volume,
    MotionVector,
    Particle,
    RayTracingHit,
    DebugPrimitive,
    UI,
    Compute,
};

// 深度预通过队列, 不写颜色, 只输出深度, 用于 HiZ 遮挡, 降低 Base Pass 重叠片元开销
class DepthPrepassRenderQueue : public IRenderQueue { /* ...  */ };
// 阴影渲染队列, 输出至阴影图, 多光源会输出至多级阴影队列
class ShadowRenderQueue : public IRenderQueue { /* ...  */ };
// 不透明队列: 主场景不透明, Alpha Mask. 内部排序: 优先按 PSO / 材质 / 缓冲绑定, 减少状态切换; 必要时可按距离由近到远做 Early-Z 优化
class OpaqueBaseRenderQueue : public IRenderQueue { /* ...  */ };
// 天空盒, 远景渲染队列
class SkyBoxRenderQueue : public IRenderQueue { /* ...  */ };
// 半透明物体, 默认由远及近拍下, 如果使用 OIT 则排序策略改变
class TranslucentRenderQueue : public IRenderQueue { /* ...  */ };
// 体积雾, 参与介质, 体积光
class VolumeRenderQueue : public IRenderQueue { /* ...  */ };
// 处理 debug 图元使用的队列
class DebugPrimitiverQueue : public IRenderQueue { /* ...  */ };
// 自定义叠加队列, 用于选中高亮, UI 场景空间元素的渲染
class DebugPrimitiverQueue : public IRenderQueue { /* ...  */ };
// UI 渲染队列
class UIRenderQueue : public IRenderQueue { /* ...  */ };
// 粒子渲染队列
class ParticleRenderQueue : public IRenderQueue { /* ...  */ };、
// 光线追踪命中队列: 如果用硬件 RT, 收集阶段打包实例, 构建 SBT
class RayTracingHitQueue : public IRenderQueue { /* ...  */ };
// 运动矢量队列: TAA / 运动模糊用, 单独的 MV Pass 收集
class MotionVectorQueue : public IRenderQueue { /* ...  */ };
// G-Buffer队列, 用于在延迟渲染模式下对 OpaqueBaseRenderQueue 替代
class ParticleRenderQueue : public IRenderQueue { /* ...  */ };
```
在渲染线程中消费全局命令队列, 循环取出 `IRenderCommand`, 使用访问者静态派发
```cpp
class RenderQueueRouter : public IRenderQueueVisitor {
public:
    void bind(RenderView& view, RenderViewFamily& family) { currentView = &view; this->family = &family; }

    void visit(OpaqueRenderCmd& cmd) override {                       // 扇出: 一令两队列
        if (cmd.Flags & kDepthPrepassBit) currentView->getQueue(RenderQueueTag::DepthPrepass)->enqueue(&cmd, *currentView);
        currentView->getQueue(RenderQueueTag::OpaqueBase)->enqueue(&cmd, *currentView);
    }
    void visit(TranslucentRenderCmd& cmd) override {
        currentView->getQueue(RenderQueueTag::Translucent)->enqueue(&cmd, *currentView);
    }
    void visit(ShadowRenderCmd& cmd) override {                       // 级联分配: Bounds × 级联视锥
        currentView->getQueue(RenderQueueTag::Shadow)->enqueue(&cmd, *currentView);
    }
    void visit(SkyBoxRenderCmd& cmd) override { /* SkyBox 队列 */ }
    void visit(VolumeRenderCmd& cmd) override { /* Volume 队列 */ }
    void visit(MotionVectorRenderCmd& cmd) override { /* MotionVector 队列 */ }
    void visit(DispatchComputeCmd& cmd) override { family->ComputeList.push_back(&cmd); }  // 视图无关
    void visit(RaysTracingRenderCmd& cmd) override { family->RtList.push_back(&cmd); }
    // ... 其余同构
private:
    RenderView* currentView{nullptr};
    RenderViewFamily* family{nullptr};
};

// 消费阶段(渲染线程; 可并行: 每视图一个任务, 命令只读, 视图间零共享写):
for (RenderView& view : family.Views) {
    Router.bind(view, family);
    for (IRenderCommand* cmd : family.Commands)
        if (view.test(*cmd)) cmd->dispatch(Router);     // 视锥+掩码剔除 -> 双分发路由
}
for (RenderView& view : family.Views)
    for (auto& q : view.Queues) q->sort();              // 每队列独立排序, 可并行
```


在 `IRenderProxy` 中需要指定对应 `RenderView`, 而在每一帧最后的 Draw 命令调用之后把所有的提交组合成一个 `RenderViewFamily` 中, 并会传递一个信号唤醒渲染线程, 然后渲染线程开始处理 `RenderViewFamily` 
构建(每视图子图)：`rdg::RDG g("frame")`  ->  `SceneRenderGraph::build(g, view, family, ...)`, 按 IScenePass 注册表固定顺序（Shadow -> Cull -> Cluster -> Geometry -> Transparent -> Debug -> Bloom -> UI）逐 Pass declare()：声明资源访问（`g.read/write(SceneColor, Depth, ShadowMap...)`）+ addRenderPass。主干只消费队列：执行回调只捕获 Impl 指针（RdgCache 跨帧复用契约）, 本帧队列指针经构建期写入（与现有 ShadowEnabled/LightViewProj 同模式）。SceneCapture = 独立 RDG 子图输出离屏纹理, 主 UI Pass 采样；递归捕获靠 CaptureDepth 截断。
编译：g.compile(cache)  ->  RdgPlan(纯 CPU 图算法); 构图哈希命中直接复用缓存计划.
执行 = 录制：RdgExecutor::execute(plan, *commandList, ctx), 按拓扑序逐 Pass 插屏障, 调回调; 回调内逐条消费队列

在执行 RDG 之后, 生成 `RHIRenderCmd`, 并将其推入 `RHICmdList` 中
[TODO]:
