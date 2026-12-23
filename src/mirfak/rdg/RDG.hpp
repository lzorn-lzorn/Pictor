#pragma once
// ============================================================================
// RDG.hpp — Render Dependency Graph(帧图)
// ============================================================================
//
// [在渲染分层中的位置] 见设计提案第 1 节:
//   RHI(infra)      = 硬件抽象(资源/命令/同步原语), 可独立使用;
//   RDG(mirfak::rdg)= RHI 之上的声明式帧调度器: 依赖(RAW/WAR/WAW)、
//                     拓扑排序、生命周期、显存别名、屏障推导。
//   它是"上层框架", 不是"接口封装": Pass 回调内直接面对 rhi::RCommandList,
//   编译产物就是 RHI 命令序列。
//
// [两阶段构建]
//   RDG::create*/read/write/add*Pass   声明期: 只记录描述, 不碰设备
//   RDG::compile(RdgCache)             编译期: 纯 CPU 图算法 → RdgPlan
//   RdgExecutor::execute(Plan, Cmd)    执行期: 别名分配 + 屏障插入 + 回调
//
//   compile 与 execute 分离: 图算法可无 GPU 单测; 计划按构图哈希缓存,
//   跨帧复用、窗口尺寸变化后重编、换设备重编。
//
// [瞬态资源与别名]
//   瞬态(Transient)资源不跨帧存活: 编译期为它们计算 [FirstUse, LastUse]
//   区间; 执行期按 MemoryRequirements 经 infra 的 RTransientHeap
//   (suballocate + createPlaced*)动态分配, 帧内区间复用由执行期占位记账
//   补别名 drain 屏障。后端不支持 placed resource 时自动退化为独立申请,
//   功能不变, 仅失去别名收益。(评审修复 M2: 原"编译期虚拟堆贪心区间
//   分配器"及其 AliasOffset/SizeEstimate 产物为死代码, 已删除。)
//
// [屏障]
//   RDG 保留自有状态枚举(ERdgState)再映射到 rhi::EResourceState —— 图算法
//   不依赖后端状态表演化。Pass 通过 read()/write() 显式声明所需状态,
//   执行器在 Pass 边界插入最少屏障, 同一 Pass 内的多次访问合并。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace pictor::mirfak::rdg {

inline constexpr uint32_t InvalidId = ~0u;

// ============================================================================
// 1. 句柄
// ============================================================================

/** @brief 轻量资源句柄; 资源本体由 RDG 集中持有。 */
struct ResourceId
{
    uint32_t Value{InvalidId};

    [[nodiscard]] constexpr bool isValid() const noexcept { return Value != InvalidId; }
    friend constexpr bool operator==(ResourceId const&, ResourceId const&) noexcept = default;
    friend constexpr bool operator<(ResourceId const& A, ResourceId const& B) noexcept
    {
        return A.Value < B.Value;
    }
};

/** @brief 轻量 Pass 句柄。 */
struct PassId
{
    uint32_t Value{InvalidId};

    [[nodiscard]] constexpr bool isValid() const noexcept { return Value != InvalidId; }
    friend constexpr bool operator==(PassId const&, PassId const&) noexcept = default;
    friend constexpr bool operator<(PassId const& A, PassId const& B) noexcept
    {
        return A.Value < B.Value;
    }
};

// ============================================================================
// 2. 访问模式与资源状态
// ============================================================================

enum class EAccess : uint8_t
{
    Read      = 1 << 0,
    Write     = 1 << 1,
    // 保留(评审修复 L8): ReadWrite 是 operator| 组合结果的语义完备值, 读写
    // 均由 read()/write() 各自声明; 当前无调用点, 长期无使用者可删。
    ReadWrite = Read | Write,
};

constexpr EAccess operator|(EAccess A, EAccess B) noexcept
{
    return static_cast<EAccess>(static_cast<uint8_t>(A) | static_cast<uint8_t>(B));
}

/** @brief RDG 自有资源状态(刻意不复用 rhi::EResourceState)。 */
enum class ERdgState : uint8_t
{
    Undefined,
    Common,
    VertexBuffer,
    IndexBuffer,
    UniformBuffer,
    StorageBuffer,
    IndirectArgument,
    CopySrc,
    CopyDst,
    ColorAttachment,
    DepthWrite,
    DepthRead,
    ShaderReadOnly,
    ShaderStorage,
    Present,
};

[[nodiscard]] constexpr rhi::EResourceState toRHIState(ERdgState State) noexcept
{
    switch (State) {
        case ERdgState::Undefined:         return rhi::EResourceState::Undefined;
        case ERdgState::Common:            return rhi::EResourceState::General;        case ERdgState::VertexBuffer:      return rhi::EResourceState::VertexBuffer;
        case ERdgState::IndexBuffer:       return rhi::EResourceState::IndexBuffer;
        case ERdgState::UniformBuffer:     return rhi::EResourceState::UniformBuffer;
        case ERdgState::StorageBuffer:     return rhi::EResourceState::StorageBuffer;
        case ERdgState::IndirectArgument:  return rhi::EResourceState::IndirectArgument;
        case ERdgState::CopySrc:           return rhi::EResourceState::CopySrc;
        case ERdgState::CopyDst:           return rhi::EResourceState::CopyDst;
        case ERdgState::ColorAttachment:   return rhi::EResourceState::ColorAttachment;
        case ERdgState::DepthWrite:        return rhi::EResourceState::DepthStencilWrite;
        case ERdgState::DepthRead:         return rhi::EResourceState::DepthStencilRead;
        case ERdgState::ShaderReadOnly:    return rhi::EResourceState::ShaderReadOnly;
        case ERdgState::ShaderStorage:     return rhi::EResourceState::ShaderStorage;
        case ERdgState::Present:           return rhi::EResourceState::Present;
    }
    return rhi::EResourceState::General;
}

/** @brief 该状态是否为写状态(用于依赖类型与状态推进)。 */
[[nodiscard]] constexpr bool isWriteState(ERdgState State) noexcept
{
    switch (State) {
        case ERdgState::Undefined:
        case ERdgState::Common:
        case ERdgState::VertexBuffer:
        case ERdgState::IndexBuffer:
        case ERdgState::UniformBuffer:
        case ERdgState::CopySrc:
        case ERdgState::DepthRead:
        case ERdgState::ShaderReadOnly:
        case ERdgState::Present:
            return false;
        default:
            // CopyDst 是纯写状态(评审修复): 连续 CopyDst 写同一资源的相邻
            // copy pass 属 WAW, 此前判非写 → 二者间无任何依赖屏障, 写未同步。
            return true;
    }
}

// ============================================================================
// 3. 资源描述
// ============================================================================

struct TextureDesc
{
    rhi::EFormat      Format{rhi::EFormat::RGBA8_UNorm};
    rhi::EImageUsage  Usage{ infra::Flags<rhi::EImageUsage_t>(rhi::EImageUsage_t::Target) | rhi::EImageUsage_t::Sampled };
    uint32_t          Width{1}, Height{1}, Depth{1}, MipLevels{1}, ArrayLayers{1};
    rhi::ESampleCount Samples{rhi::ESampleCount::Count1};
    bool              Transient{true};     // 参与别名复用
    bool              External{false};     // 导入外部图像(交换链/持久 RT)
    std::shared_ptr<rhi::RImage> Imported; // External 时提供
    // 契约(评审修复 L1): Name 是 string_view 视图 —— 调用方须保证其指向的
    // 字符在 RDG 存活期间有效。声明期不拷贝、不入构图哈希(改名不击穿计划
    // 缓存); 执行期才拷贝进 DebugName, 悬垂视图届时才会 UB。
    std::string_view  Name{};
    // External 资源的跨帧进入状态: 编译状态机的初值(见 compileGraph)。
    // 默认为 Undefined = 上帧内容丢弃(交换链 acquire 语义, 正确且必要);
    // 需要跨帧保留内容(如 ClearBackbuffer=false 的 Load=Load 累积)时,
    // 调用方须显式给出真实进入状态, 否则首屏障 Undefined→X 会丢弃内容。
    ERdgState         InitialState{ERdgState::Undefined};

    bool operator==(TextureDesc const&) const = default;
};

struct BufferDesc
{
    rhi::DeviceSizeType Size{0};
    rhi::EBufferUsage   Usage{};
    bool                Transient{true};
    bool                External{false};
    std::shared_ptr<rhi::RBuffer> Imported;
    // 契约同 TextureDesc::Name(评审修复 L1): 视图语义, 声明期不拷贝、不入
    // 构图哈希; 调用方须保证字符串在图存活期间有效。
    std::string_view    Name{};
    // 同 TextureDesc::InitialState: 外部缓冲的跨帧进入状态(默认 Undefined)。
    ERdgState           InitialState{ERdgState::Undefined};

    bool operator==(BufferDesc const&) const = default;
};

struct RenderTargetDesc
{
    ResourceId Resource;
    rhi::ELoadOp  Load{rhi::ELoadOp::Clear};
    rhi::EStoreOp Store{rhi::EStoreOp::Store};
    std::optional<rhi::ClearColorValue> Clear;
};

struct DepthTargetDesc
{
    ResourceId Resource;
    bool ReadOnly{false};                   // 只读深度(如阴影图采样时的深度预pass)
    rhi::ELoadOp  Load{rhi::ELoadOp::Clear};
    rhi::EStoreOp Store{rhi::EStoreOp::Store};
    std::optional<rhi::ClearDepthStencilValue> Clear;
};

// ============================================================================
// 4. Pass 上下文与回调
// ============================================================================

class RdgExecutor;
class RDG;

/** @brief Pass 执行上下文: 屏障已插入, 回调内直接面对 RHI。 */
struct PassContext
{
    rhi::RCommandList& CommandList;

    /** @brief 渲染目标尺寸(渲染 Pass 为附件尺寸; 其余为图默认)。 */
    uint32_t RenderWidth{0};
    uint32_t RenderHeight{0};

    /** @brief 按 ResourceId 解析执行期资源(执行器填充)。 */
    [[nodiscard]] std::shared_ptr<rhi::RImageView> const& view(ResourceId) const;
    [[nodiscard]] std::shared_ptr<rhi::RImage> const& image(ResourceId) const;
    [[nodiscard]] std::shared_ptr<rhi::RBuffer> const& buffer(ResourceId) const;
    [[nodiscard]] TextureDesc const& textureDesc(ResourceId) const;
    [[nodiscard]] BufferDesc const& bufferDesc(ResourceId) const;

    // 由执行器内部填充:
    class RdgExecutor* Executor{nullptr};
};

using PassExecutor = std::function<void(PassContext&)>;

// ============================================================================
// 5. 编译产物: RdgPlan(纯 CPU, 可缓存、可单测)
// ============================================================================

/**
 * @brief 编译产物: 纯 CPU, 可缓存、可单测。
 *
 * [缓存闭包契约](评审修复 M4): 计划经 RdgCache 按构图哈希跨帧复用, 缓存
 * 命中后执行的是**原始闭包** —— PassPlan::Exec 持有的 PassExecutor 不得捕获
 * 逐帧数据(帧数据须经 PassContext 或构建侧声明读取), 否则缓存复用后回调仍
 * 读取其首帧捕获值。SceneRenderGraph 已遵守该约定(逐帧数据经图声明/上下文
 * 注入)。
 */
struct RdgPlan
{
    struct Transition
    {
        ResourceId Resource;
        ERdgState  Before{ERdgState::Undefined};
        ERdgState  After{ERdgState::Undefined};
        // 仅依赖屏障: Before == After(状态无变化)但存在跨 pass 的 RAW/WAW
        // 依赖(典型: 相邻 render pass 的附件 Store→Load, 动态渲染路径下
        // beginRendering 不插隐式依赖, 原生 Vulkan 属 UB)。执行器将其合并为
        // 一次全局屏障(General→General = ALL_COMMANDS + MemoryRead|Write),
        // 不做布局转换、不推进状态机。
        bool       DependencyOnly{false};
    };

    struct PassPlan
    {
        enum class EKind : uint8_t { Render, Compute, Copy };

        PassId  Id;
        std::string Name;
        EKind   Kind{EKind::Compute};
        PassExecutor Exec;

        std::vector<RenderTargetDesc> Colors;
        std::optional<DepthTargetDesc> Depth;

        std::vector<Transition> Transitions;   // 本 Pass 开始前插入的屏障
    };

    struct ResourcePlan
    {
        TextureDesc Texture;
        BufferDesc  Buffer;
        bool        IsBuffer{false};
        bool        External{false};
        bool        Transient{false};
        uint32_t    FirstPass{InvalidId};      // 拓扑序号(编译期)
        uint32_t    LastPass{InvalidId};
        // (评审修复 M2: 原 AliasOffset/SizeEstimate 为编译期区间分配器的死
        //  产物, 执行期按 MemoryRequirements 动态分配, 从不消费 —— 已删除)
    };

    std::vector<PassPlan> Passes;          // 拓扑序
    std::vector<ResourcePlan> Resources;   // 按 ResourceId.Value 索引
    // 跨队列显式依赖边(评审修复 M3): 计划中保留, 多队列调度迁移时生效;
    // 当前单队列后端下仅参与拓扑/裁剪, 不产生额外同步。
    std::vector<std::pair<PassId, PassId>> QueueSyncs;
    uint64_t Hash{0};                      // 构图哈希(缓存键之一)
    uint32_t RenderWidth{0}, RenderHeight{0}; // 图默认渲染尺寸
};

/**
 * @brief 编译缓存: 构图哈希 → 计划; 跨帧复用。
 * 契约(评审修复 L7): find() 返回缓存内部裸指针, 仅在下次 put() 前有效
 * (put 扩容会整体搬迁, 指针失效); put() 满 64 条时整体清空(帧图变体
 * 极少, 命中率代价远低于查找退化)。
 */
class RdgCache
{
public:
    [[nodiscard]] RdgPlan const* find(uint64_t Hash) const noexcept;
    void put(uint64_t Hash, RdgPlan Plan);
    void clear() noexcept;
    [[nodiscard]] size_t size() const noexcept { return Cache.size(); }

private:
    std::vector<std::pair<uint64_t, RdgPlan>> Cache;   // 小缓存线性查(帧图数量极少)
};

// ============================================================================
// 6. 声明期: RDG 构建器
// ============================================================================

class RDG
{
public:
    explicit RDG(std::string_view Name = "frame");
    RDG(RDG const&) = delete;
    RDG& operator=(RDG const&) = delete;

    // ---- 资源声明 ----
    [[nodiscard]] ResourceId createTexture(TextureDesc Desc);
    [[nodiscard]] ResourceId createBuffer(BufferDesc Desc);

    // ---- 访问声明(Pass 内使用前调用) ----
    void read(ResourceId Resource, ERdgState State);
    void write(ResourceId Resource, ERdgState State);

    // ---- Pass 声明 ----
    [[nodiscard]] PassId addRenderPass(std::string_view Name,
                                       std::span<RenderTargetDesc const> Colors,
                                       std::optional<DepthTargetDesc> Depth,
                                       PassExecutor Exec);
    [[nodiscard]] PassId addComputePass(std::string_view Name, PassExecutor Exec);
    [[nodiscard]] PassId addCopyPass(std::string_view Name, PassExecutor Exec);

    /**
     * @brief 跨队列依赖声明(异步计算)。
     * @note 边校验后记录并在 RdgPlan 保留(评审修复 M3): 编译期作为无资源的
     *       显式依赖边参与拓扑排序与裁剪闭包; 当前单队列后端下不产生额外
     *       同步, 多队列迁移时生效。无效句柄仅告警并忽略。
     */
    void addQueueSync(PassId From, PassId To);

    /** @brief 编译: 纯 CPU 图算法; 计划按构图哈希缓存进 RdgCache。 */
    [[nodiscard]] RdgPlan compile(RdgCache& Cache) const;

    // ---- 内省 ----
    [[nodiscard]] uint32_t resourceCount() const noexcept { return static_cast<uint32_t>(Resources.size()); }
    [[nodiscard]] uint32_t passCount() const noexcept { return static_cast<uint32_t>(Passes.size()); }
    [[nodiscard]] std::string_view name() const noexcept { return Name; }
    /** @brief 默认渲染尺寸(渲染 Pass 附件以自身尺寸为准)。 */
    void setDefaultSize(uint32_t Width, uint32_t Height) noexcept { DefaultWidth = Width; DefaultHeight = Height; }

private:
    friend class RdgExecutor;
    friend class RDGInternal;

    struct Resource
    {
        TextureDesc Texture;
        BufferDesc  Buffer;
        bool        IsBuffer{false};
    };

    struct Access
    {
        PassId     Pass;
        ERdgState  State{ERdgState::Undefined};
        EAccess    Mode{EAccess::Read};
    };

    struct Pass
    {
        PassId Id;
        std::string Name;
        RdgPlan::PassPlan::EKind Kind{RdgPlan::PassPlan::EKind::Compute};
        PassExecutor Exec;
        std::vector<RenderTargetDesc> Colors;
        std::optional<DepthTargetDesc> Depth;
        std::vector<std::pair<ResourceId, Access>> Accesses;   // 声明序(去重后)
    };

    std::string Name;
    std::vector<Resource> Resources;
    std::vector<Pass> Passes;
    // 跨队列显式依赖边(评审修复 M3): addQueueSync 记录, compile 时并入依赖
    // 边参与拓扑排序与裁剪闭包, 并保留进 RdgPlan。
    std::vector<std::pair<PassId, PassId>> QueueSyncs;
    uint32_t DefaultWidth{0}, DefaultHeight{0};

    // 声明期挂起访问暂存区: read()/write() 先写入, 下一个 add*Pass 一次性
    // 冲刷进该 Pass 的访问列表. 实例成员随图隔离, 同线程交错构建多张图互不
    // 干扰(曾用 thread_local 承载, 交错构建时会互相顶掉).
    std::vector<std::tuple<ResourceId, ERdgState, EAccess>> PendingAccesses;
};

// ============================================================================
// 7. 执行期
// ============================================================================

/** @brief 一次执行解析出的设备资源(供 PassContext 查询)。 */
struct ExecContext
{
    std::vector<std::shared_ptr<rhi::RImage>>     Images;
    std::vector<std::shared_ptr<rhi::RImageView>> ImageViews;
    std::vector<std::shared_ptr<rhi::RBuffer>>    Buffers;
};

class RdgExecutor
{
public:
    /**
     * @brief 构造执行器。
     * @param FrameSlots 在途帧槽位数(与 RhiSystem 对齐): 瞬态堆按槽位独立,
     *                   槽位 fence 退休后才复用同一堆内存(P0-4 跨帧别名)。
     */
    explicit RdgExecutor(rhi::RDevice& Device, uint32_t FrameSlots = 2);
    ~RdgExecutor();

    RdgExecutor(RdgExecutor const&) = delete;
    RdgExecutor& operator=(RdgExecutor const&) = delete;

    /**
     * @brief 帧首(命令列表 begin 后、execute 前): 切换到 SlotIndex 的独立
     *        瞬态堆集, 并在该槽位堆被复用(非首轮)时插入一次全管线 drain
     *        屏障 —— 上一轮帧的 GPU 写对该堆的后续访问可见(跨帧别名闭环)。
     */
    void beginFrame(uint32_t SlotIndex, rhi::RCommandList& CommandList);

    /**
     * @brief 执行计划: 分配瞬态资源(别名)→ 按序插屏障 → 跑回调。
     *        帧内别名复用点(前占资源已交还、新区间分配给新资源)自动补
     *        Undefined 转换 + 全管线 drain 屏障(P0-4)。
     * @param Out 解析出的设备资源(帧末 releaseTransient 后可丢弃)
     */
    void execute(RdgPlan const& Plan, rhi::RCommandList& CommandList, ExecContext& Out);

    /** @brief 帧末: 全部瞬态子分配交还当前槽位堆(下一轮同槽位帧复用)。 */
    void releaseTransient() noexcept;

    /**
     * @brief 设备失效清理(评审修复): 全部瞬态堆/材质化缓存/内存需求缓存/
     *        执行期状态机绑定旧设备对象 —— 设备丢失重建后必须调用, 否则
     *        新设备上继续复用旧设备资源(崩溃/黑图)。调用前提: 无在途录制
     *        (渲染线程已 join), 与 RenderService::invalidateDeviceResources
     *        同一窗口。调用后按 FrameSlots 复原槽位结构, 执行器可继续
     *        beginFrame/execute(设备恢复复用契约, 评审修复 H11)。
     */
    void invalidate() noexcept;

private:
    friend struct PassContext;

    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak::rdg
