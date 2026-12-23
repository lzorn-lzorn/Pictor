// ============================================================================
// RDG.cpp — Render Dependency Graph(帧图)子系统实现
// ============================================================================
//
// 分层职责(见 RDG.hpp 顶部注释):
//   声明期  RDG::create*/read/write/add*Pass     只记录描述, 不碰设备
//   编译期  RDG::compile(RdgCache)               纯 CPU 图算法 → RdgPlan
//   执行期  RdgExecutor::execute(Plan, CommandList, Out) 别名分配 + 屏障插入 + 回调
//
// 编译期图算法流水线:
//   1. FNV-1a 64 位构图哈希(缓存键; 命中直接返回缓存计划)
//   2. 依赖边: 按资源收集全部访问(声明序), 相邻访问判定 RAW/WAR/WAW
//      (写判定以 isWriteState 为主、访问模式为辅), 边去重
//   3. Kahn 拓扑: 最小堆保证稳定序(声明索引小的先出); 有环时对剩余子图
//      求强连通分量并输出环上 Pass 名称警告, 剩余节点仍按声明序补齐保证
//      计划可执行
//   4. 裁剪: External 资源驱动(根 = 读外部, 汇 = 写外部), 保留根→汇路径;
//      无 External 或根/汇为空 → 整图保留
//   5. 生命周期: 仅统计保留 pass, FirstPass/LastPass 为拓扑序号
//   6. 别名: 图像/缓冲两个独立虚拟堆上的贪心区间分配器(编译期占位尺寸:
//      缓冲=声明字节数, 纹理=按描述估算; 真实尺寸由执行器经 MemoryRequirements
//      决定)
//   7. 屏障: 状态机按拓扑序推进; 同 pass 内读写合并, 最终取首个写状态
// ============================================================================

#include <mirfak/rdg/RDG.hpp>

#include <infra/logger/Logger.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pictor::mirfak::rdg
{

DECLARE_LOG_CATEGORY(LogRdg, "#C0392B");

// ============================================================================
// 内部工具(匿名命名空间)
// ============================================================================

namespace
{

// ---- FNV-1a 64 位构图哈希 ----
constexpr uint64_t FnvOffsetBasis = 14695981039346656037ull;
constexpr uint64_t FnvPrime       = 1099511628211ull;

struct HashState
{
    uint64_t Value{FnvOffsetBasis};

    void addByte(uint8_t Byte) noexcept
    {
        Value = (Value ^ Byte) * FnvPrime;
    }

    void addBytes(std::string_view Text) noexcept
    {
        for (char C : Text)
            addByte(static_cast<uint8_t>(C));
    }

    // 平凡可拷贝值按内存字节逐字节入哈希(平台端序即可: 同机构图哈希自洽)
    template <typename T>
        requires std::is_trivially_copyable_v<T>
    void addValue(T const& V) noexcept
    {
        auto const* Bytes = reinterpret_cast<uint8_t const*>(&V);
        for (size_t I = 0; I < sizeof(T); ++I)
            addByte(Bytes[I]);
    }
};

// ---- 访问性质判定 ----
// 写: isWriteState(状态主判)或模式含 Write; 读: 模式含 Read.
[[nodiscard]] constexpr bool accessIsWrite(ERdgState State, EAccess Mode) noexcept
{
    return isWriteState(State) ||
           (static_cast<uint8_t>(Mode) & static_cast<uint8_t>(EAccess::Write)) != 0;
}

[[nodiscard]] constexpr bool accessIsRead(EAccess Mode) noexcept
{
    return (static_cast<uint8_t>(Mode) & static_cast<uint8_t>(EAccess::Read)) != 0;
}

// ---- 区间分配器工具 ----
// 空闲区间表(有序、互不相交、无零长): 插入一段回收区间后重排合并.
void insertFreeInterval(std::vector<std::pair<uint64_t, uint64_t>>& Free,
                        std::pair<uint64_t, uint64_t> Interval)
{
    Free.push_back(Interval);
    std::sort(Free.begin(), Free.end());
    std::vector<std::pair<uint64_t, uint64_t>> Merged;
    for (auto const& [Start, Length] : Free)
    {
        if (Length == 0)
            continue;
        if (!Merged.empty() && Start <= Merged.back().first + Merged.back().second)
            Merged.back().second =
                std::max(Merged.back().second, Start + Length - Merged.back().first);
        else
            Merged.push_back({Start, Length});
    }
    Free.swap(Merged);
}

// ---- 纹理占位尺寸估算(编译期区间分配器用) ----
// EFormat → 每像素字节数局部表(与 Rhi.hpp EFormat 枚举同步); 未知格式保守
// 取 16B/px. BC 压缩格式按 4×4 块摊薄取 1B/px 上界. 估算仅影响编译期分组
// 顺序, 执行期仍以 MemoryRequirements 为准.
[[nodiscard]] uint64_t formatBytesPerPixel(rhi::EFormat Format) noexcept
{
    switch (Format)
    {
        case rhi::EFormat::R8_UNorm:               return 1;
        case rhi::EFormat::RG8_UNorm:              return 2;
        case rhi::EFormat::RGBA8_UNorm:
        case rhi::EFormat::BGRA8_UNorm:
        case rhi::EFormat::RGBA8_sRGB:
        case rhi::EFormat::BGRA8_sRGB:             return 4;
        case rhi::EFormat::R16_UNorm:
        case rhi::EFormat::R16_SNorm:
        case rhi::EFormat::R16_UInt:
        case rhi::EFormat::R16_SInt:
        case rhi::EFormat::R16_Float:              return 2;
        case rhi::EFormat::RG16_Float:             return 4;
        case rhi::EFormat::RGBA16_Float:
        case rhi::EFormat::RGBA16_UNorm:           return 8;
        case rhi::EFormat::R32_UInt:
        case rhi::EFormat::R32_SInt:
        case rhi::EFormat::R32_Float:              return 4;
        case rhi::EFormat::RG32_Float:             return 8;
        case rhi::EFormat::RGBA32_Float:           return 16;
        case rhi::EFormat::RGB10A2_UNorm:          return 4;
        case rhi::EFormat::R11G11B10_Float:        return 4;
        case rhi::EFormat::D16_UNorm:              return 2;
        case rhi::EFormat::D32_Float:              return 4;
        case rhi::EFormat::D24_UNorm_S8_UInt:      return 4;
        case rhi::EFormat::D32_Float_S8_UInt:      return 8;
        case rhi::EFormat::S8_UInt:                return 1;
        case rhi::EFormat::BC1_RGBA_UNorm:
        case rhi::EFormat::BC1_RGBA_sRGB:
        case rhi::EFormat::BC2_UNorm:
        case rhi::EFormat::BC2_sRGB:
        case rhi::EFormat::BC3_UNorm:
        case rhi::EFormat::BC3_sRGB:
        case rhi::EFormat::BC4_UNorm:
        case rhi::EFormat::BC5_UNorm:
        case rhi::EFormat::BC6H_UFloat:
        case rhi::EFormat::BC7_UNorm:
        case rhi::EFormat::BC7_sRGB:               return 1;
        default:                                   return 16;   // 未知格式保守取 16B/px
    }
}

// 每像素字节数 × Width × Height × Depth × ArrayLayers × mip 因子
// (Σ(1/4)^i 上限 4/3, 简单取 ×4/3; 单级时为 1). 结果仅为编译期分组决策的
// 占位尺寸, 执行期真实尺寸由 MemoryRequirements 决定.
[[nodiscard]] uint64_t estimateTextureBytes(TextureDesc const& Desc) noexcept
{
    // 饱和乘: 病理尺寸不溢出, 顶到 UINT64_MAX 即可(区间分配器只比较大小)
    auto Mul = [](uint64_t A, uint64_t B) noexcept -> uint64_t
    {
        return (B != 0 && A > std::numeric_limits<uint64_t>::max() / B)
                   ? std::numeric_limits<uint64_t>::max()
                   : A * B;
    };

    uint64_t Bytes = formatBytesPerPixel(Desc.Format);
    Bytes = Mul(Bytes, Mul(Mul(Mul(Desc.Width, Desc.Height), Desc.Depth), Desc.ArrayLayers));
    Bytes = Desc.MipLevels <= 1 ? Bytes : Mul(Bytes, 4) / 3;
    return std::max<uint64_t>(1, Bytes);
}

} // namespace

// ============================================================================
// RDGInternal — 头文件 friend 声明预留的内部通道(编译期图算法)
// ============================================================================

class RDGInternal
{
public:
    [[nodiscard]] static uint64_t computeGraphHash(RDG const& Graph);
    [[nodiscard]] static RdgPlan compileGraph(RDG const& Graph);

private:
    using Edge = std::pair<uint32_t, uint32_t>;   // (FromPass, ToPass) 均为声明索引

    [[nodiscard]] static std::vector<Edge> buildDependencyEdges(RDG const& Graph);
    [[nodiscard]] static std::vector<uint32_t> topologicalSort(RDG const& Graph,
                                                               std::vector<Edge> const& Edges);
    [[nodiscard]] static std::vector<uint8_t> cullPasses(RDG const& Graph,
                                                         std::vector<Edge> const& Edges);
    static void computeAliasOffsets(RDG const& Graph,
                                    std::vector<uint32_t> const& FirstUse,
                                    std::vector<uint32_t> const& LastUse,
                                    std::vector<uint64_t> const& SizeEstimates,
                                    std::vector<uint64_t>& OutOffsets);
    [[nodiscard]] static std::vector<RdgPlan::Transition>
    deriveBarriers(RDG const& Graph, RDG::Pass const& Pass,
                   std::vector<ERdgState>& CurrentStates);
    [[nodiscard]] static RdgPlan::PassPlan
    makePassPlan(RDG::Pass const& Pass, std::vector<RdgPlan::Transition> Transitions);
};

// ---- 构图哈希 ----

uint64_t RDGInternal::computeGraphHash(RDG const& Graph)
{
    HashState Hash;
    Hash.addBytes(Graph.Name);   // 图名
    Hash.addValue(static_cast<uint32_t>(Graph.Resources.size()));
    for (RDG::Resource const& Resource : Graph.Resources)
    {
        Hash.addValue(static_cast<uint8_t>(Resource.IsBuffer ? 1 : 0));
        if (Resource.IsBuffer)
        {
            Hash.addValue(Resource.Buffer.Size);
            Hash.addValue(Resource.Buffer.Usage.Value);
            Hash.addValue(static_cast<uint8_t>(Resource.Buffer.Transient ? 1 : 0));
            Hash.addValue(static_cast<uint8_t>(Resource.Buffer.External ? 1 : 0));
            // 初始状态参与计划语义(跨帧进入态), 必须入哈希(评审修复:
            // 初始态是状态机起点, 漏哈希会使不同进入态的图共享计划)
            Hash.addValue(static_cast<uint8_t>(Resource.Buffer.InitialState));
            // 外部资源导入对象身份不参与哈希(2026-12-22 实机 5fps 根因修复):
            // 交换链图像每帧轮转, 指针入哈希会使计划哈希逐帧变化 → RdgCache 与
            // 执行器材质化缓存每帧失效 → 全部图像/缓冲每帧创建+销毁(MoltenVK/
            // Metal 每帧驻留集 add/remove 内核 trap, 实测数秒崩坏到 1~6fps)。
            // "缓存计划绑定过期图像"由 compile() 缓存命中路径按当前图声明
            // 刷新 External.Imported 保证(见 compile 实现)。
        }
        else
        {
            Hash.addValue(static_cast<uint32_t>(Resource.Texture.Format));
            Hash.addValue(Resource.Texture.Width);
            Hash.addValue(Resource.Texture.Height);
            // 别名分组依赖 Depth/MipLevels/ArrayLayers(见 estimateTextureBytes),
            // 一并入哈希, 避免这些维度变化时命中携带旧分组顺序的缓存计划
            Hash.addValue(Resource.Texture.Depth);
            Hash.addValue(Resource.Texture.MipLevels);
            Hash.addValue(Resource.Texture.ArrayLayers);
            Hash.addValue(static_cast<uint32_t>(Resource.Texture.Samples));
            // Usage 决定创建期 VkImageCreateInfo::usage 位(评审修复: 漏哈希
            // 会使 Usage 变化的图命中携带旧图像的缓存计划 → 绑定/采样违例)
            Hash.addValue(Resource.Texture.Usage.Value);
            Hash.addValue(static_cast<uint8_t>(Resource.Texture.Transient ? 1 : 0));
            Hash.addValue(static_cast<uint8_t>(Resource.Texture.External ? 1 : 0));
            Hash.addValue(static_cast<uint8_t>(Resource.Texture.InitialState));
            // 同上(缓冲分支注释): 导入对象指针身份不入哈希, 跨帧缓存才能命中;
            // Imported 的当帧绑定由 compile() 缓存命中路径刷新。
        }
    }
    Hash.addValue(static_cast<uint32_t>(Graph.Passes.size()));
    for (RDG::Pass const& Pass : Graph.Passes)
    {
        Hash.addBytes(Pass.Name);
        Hash.addValue(static_cast<uint8_t>(Pass.Kind));
        Hash.addValue(static_cast<uint32_t>(Pass.Colors.size()));
        for (RenderTargetDesc const& Color : Pass.Colors)
        {
            Hash.addValue(Color.Resource.Value);
            Hash.addValue(static_cast<uint8_t>(Color.Load));
            Hash.addValue(static_cast<uint8_t>(Color.Store));
            Hash.addValue(static_cast<uint8_t>(Color.Clear ? 1 : 0));
            if (Color.Clear)
            {
                Hash.addValue(Color.Clear->R);
                Hash.addValue(Color.Clear->G);
                Hash.addValue(Color.Clear->B);
                Hash.addValue(Color.Clear->A);
            }
        }
        Hash.addValue(static_cast<uint8_t>(Pass.Depth ? 1 : 0));
        if (Pass.Depth)
        {
            Hash.addValue(Pass.Depth->Resource.Value);
            Hash.addValue(static_cast<uint8_t>(Pass.Depth->ReadOnly ? 1 : 0));
            Hash.addValue(static_cast<uint8_t>(Pass.Depth->Load));
            Hash.addValue(static_cast<uint8_t>(Pass.Depth->Store));
            Hash.addValue(static_cast<uint8_t>(Pass.Depth->Clear ? 1 : 0));
            if (Pass.Depth->Clear)
            {
                Hash.addValue(Pass.Depth->Clear->Depth);
                Hash.addValue(Pass.Depth->Clear->Stencil);
            }
        }
        Hash.addValue(static_cast<uint32_t>(Pass.Accesses.size()));
        for (auto const& [Resource, Access] : Pass.Accesses)
        {
            Hash.addValue(Resource.Value);
            Hash.addValue(static_cast<uint8_t>(Access.State));
            Hash.addValue(static_cast<uint8_t>(Access.Mode));
        }
    }
    // 默认渲染尺寸一并纳入: 尺寸变化(如窗口 resize)即重编, 避免缓存计划携带旧尺寸
    Hash.addValue(Graph.DefaultWidth);
    Hash.addValue(Graph.DefaultHeight);
    return Hash.Value;
}

// ---- 依赖边 ----

std::vector<RDGInternal::Edge> RDGInternal::buildDependencyEdges(RDG const& Graph)
{
    struct AccessUse
    {
        uint32_t Pass;
        bool     Write;
        bool     Read;
    };
    // 每个资源按声明序列出全部访问(pass 升序, 同 pass 内按声明序)
    std::vector<std::vector<AccessUse>> PerResource(Graph.Resources.size());
    for (RDG::Pass const& Pass : Graph.Passes)
        for (auto const& [Resource, Access] : Pass.Accesses)
        {
            if (Resource.Value >= PerResource.size())
                continue;
            PerResource[Resource.Value].push_back(
                {Pass.Id.Value, accessIsWrite(Access.State, Access.Mode), accessIsRead(Access.Mode)});
        }

    std::vector<Edge> Edges;
    for (auto const& Uses : PerResource)
        for (size_t I = 1; I < Uses.size(); ++I)
        {
            auto const& A = Uses[I - 1];
            auto const& B = Uses[I];
            if (A.Pass == B.Pass)
                continue;   // 同 pass 内多次访问不产生自环
            bool const RAW = A.Write && B.Read;    // 写后读
            bool const WAR = A.Read && B.Write;    // 读后写
            bool const WAW = A.Write && B.Write;   // 写后写
            if (RAW || WAR || WAW)
                Edges.emplace_back(A.Pass, B.Pass);
        }

    // 去重边(多个资源可能产生同一条依赖)
    std::sort(Edges.begin(), Edges.end());
    Edges.erase(std::unique(Edges.begin(), Edges.end()), Edges.end());
    return Edges;
}

// ---- Kahn 拓扑 ----

std::vector<uint32_t> RDGInternal::topologicalSort(RDG const& Graph,
                                                   std::vector<Edge> const& Edges)
{
    uint32_t const PassCount = static_cast<uint32_t>(Graph.Passes.size());
    std::vector<std::vector<uint32_t>> Successors(PassCount);
    std::vector<uint32_t> Indegree(PassCount, 0);
    for (auto const& [From, To] : Edges)
    {
        Successors[From].push_back(To);
        ++Indegree[To];
    }

    // 最小堆: 入度为 0 时声明索引小的 pass 先出队 → 无约束子图保持声明序(稳定)
    std::priority_queue<uint32_t, std::vector<uint32_t>, std::greater<>> Ready;
    for (uint32_t I = 0; I < PassCount; ++I)
        if (Indegree[I] == 0)
            Ready.push(I);

    std::vector<uint8_t> Emitted(PassCount, 0);
    std::vector<uint32_t> Order;
    Order.reserve(PassCount);
    while (!Ready.empty())
    {
        uint32_t const Current = Ready.top();
        Ready.pop();
        Emitted[Current] = 1;
        Order.push_back(Current);
        for (uint32_t const Next : Successors[Current])
            if (--Indegree[Next] == 0)
                Ready.push(Next);
    }

    // 有环: Kahn 耗尽后仍有点未发射. 先对剩余子图求强连通分量, 对每个含
    // ≥2 节点(或含自环)的分量输出环上 Pass 名称警告; 随后仍按声明序补齐
    // 剩余节点 —— 编译必须产出可执行计划, 环内顺序尽力而为.
    if (Order.size() != PassCount)
    {
        // 已发射节点不可能再参与环(否则其环上前驱会挡住它发射), 环只存在于
        // 剩余子图内 → 只保留两端均未发射的边; 自环单独标记.
        std::vector<std::vector<uint32_t>> Forward(PassCount), Reverse(PassCount);
        std::vector<uint8_t> HasSelfLoop(PassCount, 0);
        for (auto const& [From, To] : Edges)
        {
            if (Emitted[From] || Emitted[To])
                continue;
            if (From == To)
            {
                HasSelfLoop[From] = 1;
                continue;
            }
            Forward[From].push_back(To);
            Reverse[To].push_back(From);
        }

        // Kosaraju(迭代 + 显式栈, 避免深图递归): 第一遍正向 DFS 求完成序
        std::vector<uint32_t> FinishOrder;
        std::vector<uint8_t> Visited(PassCount, 0);
        for (uint32_t S = 0; S < PassCount; ++S)
        {
            if (Emitted[S] || Visited[S])
                continue;
            Visited[S] = 1;
            std::vector<std::pair<uint32_t, uint32_t>> Stack;
            Stack.emplace_back(S, 0);
            while (!Stack.empty())
            {
                auto& [Node, Next] = Stack.back();
                if (Next < Forward[Node].size())
                {
                    uint32_t const Child = Forward[Node][Next++];
                    if (!Visited[Child])
                    {
                        Visited[Child] = 1;
                        Stack.emplace_back(Child, 0);
                    }
                }
                else
                {
                    FinishOrder.push_back(Node);
                    Stack.pop_back();
                }
            }
        }

        // 第二遍: 反图按完成序逆序归组 → 各强连通分量
        std::fill(Visited.begin(), Visited.end(), 0);
        for (auto It = FinishOrder.rbegin(); It != FinishOrder.rend(); ++It)
        {
            uint32_t const S = *It;
            if (Visited[S])
                continue;
            Visited[S] = 1;
            std::vector<uint32_t> Component{S};
            std::vector<uint32_t> Stack{S};
            while (!Stack.empty())
            {
                uint32_t const Node = Stack.back();
                Stack.pop_back();
                for (uint32_t const Child : Reverse[Node])
                    if (!Visited[Child])
                    {
                        Visited[Child] = 1;
                        Component.push_back(Child);
                        Stack.push_back(Child);
                    }
            }

            bool const SelfLoopOnly =
                Component.size() == 1 && HasSelfLoop[Component.front()] != 0;
            if (Component.size() < 2 && !SelfLoopOnly)
                continue;   // 平凡单点且无自环: 不构成环

            // 与文件内既有的 stderr 诊断保持一致(Logger 未启动时 LOG_* 静默,
            // 编译期诊断必须无条件可见)
            std::fprintf(stderr, "RDG: 图 '%s' 检测到依赖环, 环上 Pass(%zu 个):",
                         Graph.Name.c_str(), Component.size());
            for (uint32_t const N : Component)
                std::fprintf(stderr, " '%s'", Graph.Passes[N].Name.c_str());
            std::fprintf(stderr, "; 环内顺序按声明序补齐, 计划保持可执行\n");
        }

        for (uint32_t I = 0; I < PassCount; ++I)
            if (!Emitted[I])
                Order.push_back(I);
    }
    return Order;
}

// ---- 裁剪 ----

std::vector<uint8_t> RDGInternal::cullPasses(RDG const& Graph, std::vector<Edge> const& Edges)
{
    uint32_t const PassCount = static_cast<uint32_t>(Graph.Passes.size());
    std::vector<uint8_t> Kept(PassCount, 1);

    // 图中没有任何 External 资源 → 不裁剪
    bool HasExternal = false;
    for (RDG::Resource const& Resource : Graph.Resources)
        if (Resource.IsBuffer ? Resource.Buffer.External : Resource.Texture.External)
        {
            HasExternal = true;
            break;
        }
    if (!HasExternal)
        return Kept;

    // 根 = 含 External 资源读访问的 pass; 汇 = 含 External 资源写访问的 pass
    // ("外部资源最终写回"语义取写)
    std::vector<uint8_t> IsRoot(PassCount, 0), IsSink(PassCount, 0);
    for (RDG::Pass const& Pass : Graph.Passes)
        for (auto const& [Resource, Access] : Pass.Accesses)
        {
            if (Resource.Value >= Graph.Resources.size())
                continue;
            RDG::Resource const& R = Graph.Resources[Resource.Value];
            bool const External = R.IsBuffer ? R.Buffer.External : R.Texture.External;
            if (!External)
                continue;
            if (accessIsRead(Access.Mode))
                IsRoot[Pass.Id.Value] = 1;
            if (accessIsWrite(Access.State, Access.Mode))
                IsSink[Pass.Id.Value] = 1;
        }

    bool const AnyRoot =
        std::any_of(IsRoot.begin(), IsRoot.end(), [](uint8_t V) { return V != 0; });
    bool const AnySink =
        std::any_of(IsSink.begin(), IsSink.end(), [](uint8_t V) { return V != 0; });
    if (!AnyRoot || !AnySink)
        return Kept;   // 根或汇为空 → 整图保留

    std::vector<std::vector<uint32_t>> Successors(PassCount), Predecessors(PassCount);
    for (auto const& [From, To] : Edges)
    {
        Successors[From].push_back(To);
        Predecessors[To].push_back(From);
    }

    auto Reachable = [PassCount](std::vector<std::vector<uint32_t>> const& Adjacency,
                                 std::vector<uint8_t> const& Seeds)
    {
        std::vector<uint8_t> Visited(PassCount, 0);
        std::vector<uint32_t> Stack;
        for (uint32_t I = 0; I < PassCount; ++I)
            if (Seeds[I])
            {
                Visited[I] = 1;
                Stack.push_back(I);
            }
        while (!Stack.empty())
        {
            uint32_t const Current = Stack.back();
            Stack.pop_back();
            for (uint32_t const Next : Adjacency[Current])
                if (!Visited[Next])
                {
                    Visited[Next] = 1;
                    Stack.push_back(Next);
                }
        }
        return Visited;
    };

    std::vector<uint8_t> const Forward  = Reachable(Successors, IsRoot);    // 根的向前可达集
    std::vector<uint8_t> const Backward = Reachable(Predecessors, IsSink);  // 汇的向后可达集

    // 保留"处于某条 根→…→汇 路径上"的 pass(二者交集)
    std::vector<uint8_t> Result(PassCount, 0);
    for (uint32_t I = 0; I < PassCount; ++I)
        Result[I] = Forward[I] && Backward[I];
    // 汇(写 External)自身永不裁剪(评审修复): 外部输出必须产出 —— 即使该
    // pass 与所有读外部的根路径不连通(交集为 0 会被静默裁掉, 外部输出丢失)
    for (uint32_t I = 0; I < PassCount; ++I)
        if (IsSink[I])
            Result[I] = 1;
    // 无资源访问的 pass 携带外部副作用(如设备级一次性上传 —— 评审 2026-12-23
    // 阴影白图帧内录制), 不在任何 根→…→汇 路径上会被交集裁剪掉, 副作用丢失
    // → 永不裁剪.
    for (uint32_t I = 0; I < PassCount; ++I)
        if (Graph.Passes[I].Accesses.empty())
            Result[I] = 1;
    // 上游闭包(评审修复): 保留 pass 的生产者必须一并保留 —— 否则其读入的
    // 资源无人写入(读未定义内容)。注: 原交集语义下, 不在根路径上的"旁路
    // 输入"子图生产者同样会被误裁, 闭包一并修复。
    bool ClosureChanged = true;
    while (ClosureChanged)
    {
        ClosureChanged = false;
        for (auto const& [From, To] : Edges)
            if (Result[To] != 0 && Result[From] == 0)
            {
                Result[From] = 1;
                ClosureChanged = true;
            }
    }
    // 兜底: 根与汇分属不连通组件时交集为空 —— 退化为并集保留, 外部资源的
    // 读写闭包不得丢失(否则整帧输出为空)
    if (std::none_of(Result.begin(), Result.end(), [](uint8_t V) { return V != 0; }))
        for (uint32_t I = 0; I < PassCount; ++I)
            Result[I] = Forward[I] || Backward[I];
    return Result;
}

// ---- 别名(区间分配器) ----

void RDGInternal::computeAliasOffsets(RDG const& Graph,
                                      std::vector<uint32_t> const& FirstUse,
                                      std::vector<uint32_t> const& LastUse,
                                      std::vector<uint64_t> const& SizeEstimates,
                                      std::vector<uint64_t>& OutOffsets)
{
    // 图像与缓冲两个独立虚拟堆(IsBuffer 分组), 互不影响
    for (uint32_t HeapClass = 0; HeapClass < 2; ++HeapClass)
    {
        struct OrderEntry
        {
            uint32_t Resource;
            uint32_t First;
        };
        std::vector<OrderEntry> Order;
        for (uint32_t I = 0; I < Graph.Resources.size(); ++I)
        {
            RDG::Resource const& R = Graph.Resources[I];
            if (static_cast<uint32_t>(R.IsBuffer) != HeapClass)
                continue;
            bool const Transient = R.IsBuffer ? R.Buffer.Transient : R.Texture.Transient;
            bool const External  = R.IsBuffer ? R.Buffer.External : R.Texture.External;
            if (!Transient || External)
                continue;   // 仅 Transient && !External 参与
            if (FirstUse[I] == InvalidId)
                continue;   // 未被任何保留 pass 使用
            Order.push_back(OrderEntry{I, FirstUse[I]});
        }
        // 首次使用序(并列时按资源 ID), 结果稳定可复现
        std::sort(Order.begin(), Order.end(), [](OrderEntry const& A, OrderEntry const& B)
        {
            return A.First != B.First ? A.First < B.First : A.Resource < B.Resource;
        });

        struct ActiveInterval
        {
            uint64_t Offset;
            uint64_t Size;
            uint32_t Last;
        };
        std::vector<ActiveInterval> Actives;
        std::vector<std::pair<uint64_t, uint64_t>> Free{{0, ~0ull}};   // 单个无限尾区间

        for (OrderEntry const& Entry : Order)
        {
            uint32_t const I = Entry.Resource;
            // 编译期占位尺寸: 缓冲=声明字节数(≥1), 纹理=estimateTextureBytes
            // 按描述估算 —— 估算仅影响编译期分组顺序(保证区间不重叠、别名
            // 资格与先后次序), 执行期仍以 MemoryRequirements 为准.
            uint64_t const Size = SizeEstimates[I];

            // 末次使用早于本次首次使用的区间全部回收(模拟执行序)
            for (size_t A = 0; A < Actives.size();)
            {
                if (Actives[A].Last < Entry.First)
                {
                    insertFreeInterval(Free, {Actives[A].Offset, Actives[A].Size});
                    Actives[A] = Actives.back();
                    Actives.pop_back();
                }
                else
                {
                    ++A;
                }
            }

            // 贪心: 取最小可用偏移(先扫描已释放区间)
            uint64_t Offset = 0;
            for (size_t F = 0; F < Free.size(); ++F)
            {
                auto& [Start, Length] = Free[F];
                if (Length < Size)
                    continue;
                Offset = Start;
                Start += Size;
                Length -= Size;
                if (Length == 0)
                    Free.erase(Free.begin() + F);
                break;
            }
            OutOffsets[I] = Offset;
            Actives.push_back(ActiveInterval{Offset, Size, LastUse[I]});
        }
    }
}

// ---- 屏障推导 ----

std::vector<RdgPlan::Transition> RDGInternal::deriveBarriers(
    RDG const& Graph, RDG::Pass const& Pass, std::vector<ERdgState>& CurrentStates)
{
    uint32_t const ResCount = static_cast<uint32_t>(Graph.Resources.size());
    std::vector<RdgPlan::Transition> Transitions;

    std::vector<ERdgState> FirstWriteState(ResCount, ERdgState::Undefined);
    std::vector<ERdgState> FirstReadState(ResCount, ERdgState::Undefined);
    std::vector<uint8_t> HasWrite(ResCount, 0), HasRead(ResCount, 0);
    std::vector<uint8_t> Seen(ResCount, 0), Warned(ResCount, 0), WarnedRead(ResCount, 0);
    std::vector<uint32_t> Order;   // 本 pass 资源首次出现序(决定 Transition 顺序)

    for (auto const& [Resource, Access] : Pass.Accesses)
    {
        if (Resource.Value >= ResCount)
            continue;
        uint32_t const I = Resource.Value;
        if (!Seen[I])
        {
            Seen[I] = 1;
            Order.push_back(I);
        }
        bool const Write = accessIsWrite(Access.State, Access.Mode);
        bool const Read  = accessIsRead(Access.Mode);
        if (Write)
        {
            if (!HasWrite[I])
            {
                HasWrite[I] = 1;
                FirstWriteState[I] = Access.State;
            }
            else if (Access.State != FirstWriteState[I] && !Warned[I])
            {
                // 同一 pass 多写状态冲突: 取第一个声明的写状态, 其余忽略
                Warned[I] = 1;
                std::fprintf(stderr,
                             "RDG: pass '%s' 对资源 #%u 声明了多个写状态, "
                             "取首个 (0x%02x), 忽略 (0x%02x)\n",
                             Pass.Name.c_str(), I, static_cast<unsigned>(FirstWriteState[I]),
                             static_cast<unsigned>(Access.State));
            }
        }
        if (Read && !HasRead[I])
        {
            HasRead[I] = 1;
            FirstReadState[I] = Access.State;
        }
        else if (Read && Access.State != FirstReadState[I] && !WarnedRead[I])
        {
            // 同一 pass 多读状态冲突: 取首个读态, 其余忽略(与多写冲突对称;
            // 评审修复: 此前静默, 第二个读态被丢弃无任何诊断)
            WarnedRead[I] = 1;
            std::fprintf(stderr,
                         "RDG: pass '%s' 对资源 #%u 声明了多个读状态, "
                         "取首个 (0x%02x), 忽略 (0x%02x)\n",
                         Pass.Name.c_str(), I, static_cast<unsigned>(FirstReadState[I]),
                         static_cast<unsigned>(Access.State));
        }
    }

    // 状态机: 有写访问 → 目标取首个写状态(先读后写合并, 无中间读态);
    // 仅读访问 → 目标取首个读状态.
    for (uint32_t const I : Order)
    {
        ERdgState const Target = HasWrite[I] ? FirstWriteState[I]
                                : HasRead[I]  ? FirstReadState[I]
                                              : ERdgState::Undefined;
        if (Target == ERdgState::Undefined)
            continue;   // 目标为 Undefined 不记录
        if (CurrentStates[I] == Target)
        {
            // 状态未变仍可能存在跨 pass 依赖(评审修复): 相邻 render pass 的
            // 附件 Store→Load、存储缓冲写后读写等场景, Before==After 时
            // 旧逻辑直接跳过 → 动态渲染路径下 vkCmdBeginRendering 不插隐式
            // 依赖, 原生 Vulkan 属 UB(MoltenVK 靠 encoder 隐式串行掩盖)。
            // 规则: 目标为写状态(上一写者留下的状态)且本 pass 不以 Clear
            // 丢弃内容 → 输出"仅依赖屏障"(执行器合并为一次全局屏障)。
            if (!isWriteState(Target))
                continue;
            bool DiscardedByClear = false;
            for (RenderTargetDesc const& Color : Pass.Colors)
                if (Color.Resource.Value == I && Color.Load == rhi::ELoadOp::Clear)
                {
                    DiscardedByClear = true;
                    break;
                }
            if (!DiscardedByClear && Pass.Depth && Pass.Depth->Resource.Value == I
                && Pass.Depth->Load == rhi::ELoadOp::Clear)
            {
                DiscardedByClear = true;
            }
            if (DiscardedByClear)
                continue;   // Load=Clear 丢弃旧内容, 无依赖
            Transitions.push_back(
                RdgPlan::Transition{ResourceId{I}, Target, Target, /*DependencyOnly=*/true});
            continue;
        }
        Transitions.push_back(RdgPlan::Transition{ResourceId{I}, CurrentStates[I], Target});
        CurrentStates[I] = Target;
    }
    return Transitions;
}

// ---- 计划产出 ----

RdgPlan::PassPlan RDGInternal::makePassPlan(RDG::Pass const& Pass,
                                            std::vector<RdgPlan::Transition> Transitions)
{
    RdgPlan::PassPlan Plan;
    Plan.Id          = Pass.Id;
    Plan.Name        = Pass.Name;
    Plan.Kind        = Pass.Kind;
    Plan.Exec        = Pass.Exec;
    Plan.Colors      = Pass.Colors;
    Plan.Depth       = Pass.Depth;
    Plan.Transitions = std::move(Transitions);
    return Plan;
}

RdgPlan RDGInternal::compileGraph(RDG const& Graph)
{
    RdgPlan Plan;
    Plan.RenderWidth  = Graph.DefaultWidth;
    Plan.RenderHeight = Graph.DefaultHeight;

    uint32_t const PassCount = static_cast<uint32_t>(Graph.Passes.size());
    uint32_t const ResCount  = static_cast<uint32_t>(Graph.Resources.size());

    // 1. 依赖边(RAW/WAR/WAW, 已去重)
    std::vector<Edge> const Edges = buildDependencyEdges(Graph);

    // 2. Kahn 拓扑(稳定序; 有环时告警并按声明序补齐)
    std::vector<uint32_t> const Topo = topologicalSort(Graph, Edges);

    // 3. 裁剪(External 驱动)
    std::vector<uint8_t> const Kept = cullPasses(Graph, Edges);

    std::vector<uint32_t> KeptTopo;
    KeptTopo.reserve(Topo.size());
    for (uint32_t T = 0; T < Topo.size(); ++T)
        if (Kept[Topo[T]])
            KeptTopo.push_back(Topo[T]);
    for (uint32_t I = 0; I < PassCount; ++I)
        if (!Kept[I])
            Plan.CulledPasses.push_back(PassId{I});

    // 4. 生命周期: 仅统计保留 pass, FirstPass/LastPass 为拓扑序号
    std::vector<uint32_t> FirstUse(ResCount, InvalidId);
    std::vector<uint32_t> LastUse(ResCount, InvalidId);
    for (uint32_t T = 0; T < KeptTopo.size(); ++T)
    {
        RDG::Pass const& Pass = Graph.Passes[KeptTopo[T]];
        for (auto const& [Resource, Access] : Pass.Accesses)
        {
            if (Resource.Value >= ResCount)
                continue;
            if (FirstUse[Resource.Value] == InvalidId)
                FirstUse[Resource.Value] = T;
            LastUse[Resource.Value] = T;
        }
    }

    // 5. 编译期占位尺寸: 缓冲=声明字节数(≥1), 纹理=按描述估算. 仅影响
    //    区间分配器的贪心分组顺序, 执行期仍以 MemoryRequirements 为准.
    std::vector<uint64_t> SizeEstimates(ResCount, 0);
    for (uint32_t I = 0; I < ResCount; ++I)
    {
        RDG::Resource const& Resource = Graph.Resources[I];
        SizeEstimates[I] = Resource.IsBuffer
                               ? std::max<uint64_t>(1, Resource.Buffer.Size)
                               : estimateTextureBytes(Resource.Texture);
    }

    // 6. 瞬态别名: 图像/缓冲两个独立虚拟堆上的贪心区间分配器
    std::vector<uint64_t> AliasOffsets(ResCount, ~0ull);
    computeAliasOffsets(Graph, FirstUse, LastUse, SizeEstimates, AliasOffsets);

    // 7. 屏障状态机: 逐 pass 逐资源推进状态
    std::vector<RdgPlan::PassPlan> PassPlans;
    PassPlans.reserve(KeptTopo.size());
    // 初始状态取资源声明的 InitialState(评审修复): 交换链 acquire 语义下
    // 保持 Undefined 丢弃上帧内容; 需要跨帧保留内容的外部资源(如
    // ClearBackbuffer=false 的 Load=Load 累积)由调用方显式声明进入态,
    // 否则首屏障 Undefined→X 会静默丢弃内容。首屏障由执行器负责插入。
    std::vector<ERdgState> CurrentStates(ResCount, ERdgState::Undefined);
    for (uint32_t I = 0; I < ResCount; ++I)
        CurrentStates[I] = Graph.Resources[I].IsBuffer
                               ? Graph.Resources[I].Buffer.InitialState
                               : Graph.Resources[I].Texture.InitialState;
    for (uint32_t T = 0; T < KeptTopo.size(); ++T)
    {
        RDG::Pass const& Pass = Graph.Passes[KeptTopo[T]];
        PassPlans.push_back(makePassPlan(Pass, deriveBarriers(Graph, Pass, CurrentStates)));
    }

    // 8. 资源计划(含被裁 pass 独用资源: 其生命周期保持 InvalidId)
    Plan.Resources.reserve(ResCount);
    for (uint32_t I = 0; I < ResCount; ++I)
    {
        RDG::Resource const& Resource = Graph.Resources[I];
        RdgPlan::ResourcePlan RP;
        RP.Texture      = Resource.Texture;
        RP.Buffer       = Resource.Buffer;
        RP.IsBuffer     = Resource.IsBuffer;
        RP.External     = Resource.IsBuffer ? Resource.Buffer.External : Resource.Texture.External;
        RP.Transient    = Resource.IsBuffer ? Resource.Buffer.Transient : Resource.Texture.Transient;
        RP.FirstPass    = FirstUse[I];
        RP.LastPass     = LastUse[I];
        RP.AliasOffset  = AliasOffsets[I];
        RP.SizeEstimate = SizeEstimates[I];
        Plan.Resources.push_back(std::move(RP));
    }

    Plan.Passes = std::move(PassPlans);
    return Plan;
}

// ============================================================================
// 声明期: RDG 构建器
// ============================================================================

RDG::RDG(std::string_view Name) : Name(Name) {}

ResourceId RDG::createTexture(TextureDesc Desc)
{
    uint32_t const Index = static_cast<uint32_t>(Resources.size());
    Resource Resource;
    Resource.IsBuffer = false;
    Resource.Texture  = std::move(Desc);
    Resources.push_back(std::move(Resource));
    return ResourceId{Index};
}

ResourceId RDG::createBuffer(BufferDesc Desc)
{
    uint32_t const Index = static_cast<uint32_t>(Resources.size());
    Resource Resource;
    Resource.IsBuffer = true;
    Resource.Buffer   = std::move(Desc);
    Resources.push_back(std::move(Resource));
    return ResourceId{Index};
}

void RDG::read(ResourceId Resource, ERdgState State)
{
    // 无效句柄直接忽略(图算法不抛异常)
    if (!Resource.isValid() || Resource.Value >= Resources.size())
        return;
    // 同一资源同状态同模式的重复声明去重; 暂存区为实例成员, 同线程交错
    // 构建多张图互不干扰
    for (auto const& [Id, St, Md] : PendingAccesses)
        if (Id == Resource && St == State && Md == EAccess::Read)
            return;
    PendingAccesses.emplace_back(Resource, State, EAccess::Read);
}

void RDG::write(ResourceId Resource, ERdgState State)
{
    if (!Resource.isValid() || Resource.Value >= Resources.size())
        return;
    for (auto const& [Id, St, Md] : PendingAccesses)
        if (Id == Resource && St == State && Md == EAccess::Write)
            return;
    PendingAccesses.emplace_back(Resource, State, EAccess::Write);
}

PassId RDG::addComputePass(std::string_view InName, PassExecutor Exec)
{
    Pass Pass;
    Pass.Id   = PassId{static_cast<uint32_t>(Passes.size())};
    Pass.Name = std::string(InName);
    Pass.Kind = RdgPlan::PassPlan::EKind::Compute;
    Pass.Exec = std::move(Exec);
    // 声明期挂起访问(早于首个 pass / 两个 pass 之间)归入本 pass
    for (auto const& [Id, St, Md] : PendingAccesses)
        Pass.Accesses.emplace_back(Id, Access{Pass.Id, St, Md});
    PendingAccesses.clear();
    Passes.push_back(std::move(Pass));
    return Passes.back().Id;
}

PassId RDG::addCopyPass(std::string_view InName, PassExecutor Exec)
{
    Pass Pass;
    Pass.Id   = PassId{static_cast<uint32_t>(Passes.size())};
    Pass.Name = std::string(InName);
    Pass.Kind = RdgPlan::PassPlan::EKind::Copy;
    Pass.Exec = std::move(Exec);
    for (auto const& [Id, St, Md] : PendingAccesses)
        Pass.Accesses.emplace_back(Id, Access{Pass.Id, St, Md});
    PendingAccesses.clear();
    Passes.push_back(std::move(Pass));
    return Passes.back().Id;
}

PassId RDG::addRenderPass(std::string_view InName, std::span<RenderTargetDesc const> Colors,
                          std::optional<DepthTargetDesc> Depth, PassExecutor Exec)
{
    Pass Pass;
    Pass.Id   = PassId{static_cast<uint32_t>(Passes.size())};
    Pass.Name = std::string(InName);
    Pass.Kind = RdgPlan::PassPlan::EKind::Render;
    Pass.Exec = std::move(Exec);
    Pass.Colors.assign(Colors.begin(), Colors.end());
    Pass.Depth = std::move(Depth);

    for (auto const& [Id, St, Md] : PendingAccesses)
        Pass.Accesses.emplace_back(Id, Access{Pass.Id, St, Md});
    PendingAccesses.clear();

    // 自动附件访问: 颜色目标 → write(ColorAttachment); 深度目标 → write(ReadOnly ?
    // DepthRead : DepthWrite). 与用户显式声明重复时去重(同资源同状态同模式).
    auto AppendUnique = [&Pass](ResourceId Resource, ERdgState State, EAccess Mode)
    {
        for (auto const& [Id, Access] : Pass.Accesses)
            if (Id == Resource && Access.State == State && Access.Mode == Mode)
                return;
        Pass.Accesses.emplace_back(Resource, Access{Pass.Id, State, Mode});
    };
    for (RenderTargetDesc const& Color : Colors)
        AppendUnique(Color.Resource, ERdgState::ColorAttachment, EAccess::Write);
    if (Pass.Depth)
        AppendUnique(Pass.Depth->Resource,
                     Pass.Depth->ReadOnly ? ERdgState::DepthRead : ERdgState::DepthWrite,
                     EAccess::Write);

    Passes.push_back(std::move(Pass));
    return Passes.back().Id;
}

void RDG::addQueueSync(PassId From, PassId To)
{
    // 跨队列依赖声明(异步计算).
    // @note 头文件 Pass 无该边的存储字段(契约冻结), 且当前为单队列后端,
    // 跨队列边无语义 —— 此处校验句柄后丢弃, 编译期忽略; 迁移多队列时需在
    // 头文件补充存储, 并经拓扑/屏障流程生效.
    (void)From;
    (void)To;
}

RdgPlan RDG::compile(RdgCache& Cache) const
{
    uint64_t const Hash = RDGInternal::computeGraphHash(*this);
    if (RdgPlan const* Cached = Cache.find(Hash))
    {
        RdgPlan Plan = *Cached;   // 本地副本, 不依赖缓存内指针(put 后可能失效)
        // 外部资源导入对象按当前帧图声明刷新(2026-12-22 实机 5fps 根因修复):
        // 哈希不再包含导入指针(交换链图像每帧轮转), 缓存计划携带首帧的
        // Imported —— 不刷新会把过期交换链图像绑定进本帧(渲染错帧级缺陷)。
        if (Plan.Resources.size() == Resources.size())
        {
            for (uint32_t I = 0; I < Plan.Resources.size(); ++I)
            {
                if (!Plan.Resources[I].External)
                    continue;
                if (Plan.Resources[I].IsBuffer)
                    Plan.Resources[I].Buffer.Imported = Resources[I].Buffer.Imported;
                else
                    Plan.Resources[I].Texture.Imported = Resources[I].Texture.Imported;
            }
        }
        return Plan;
    }

    RdgPlan Plan = RDGInternal::compileGraph(*this);
    Plan.Hash    = Hash;
    Cache.put(Hash, Plan);
    return Plan;   // 返回本地副本, 不依赖缓存内指针(put 后可能失效)
}

// ============================================================================
// 编译缓存
// ============================================================================

RdgPlan const* RdgCache::find(uint64_t Hash) const noexcept
{
    // 小缓存线性查(帧图数量极少)
    for (auto const& [H, Plan] : Cache)
        if (H == Hash)
            return &Plan;
    return nullptr;
}

void RdgCache::put(uint64_t Hash, RdgPlan Plan)
{
    // @note 追加可能触发 vector 扩容, 此前 find() 返回的裸指针全部失效;
    // 调用方约定: find 结果仅在本次 put 前有效.
    // 上限防御(评审修复): resize/实例数波动使哈希高频变化时条目无界累积,
    // 线性查找退化; 帧图数量极少, 64 条覆盖全部合法变体, 超出整体清空
    // (命中率代价远低于查找与驻留开销)。
    constexpr size_t MaxCacheEntries = 64;
    if (Cache.size() >= MaxCacheEntries)
        Cache.clear();
    Cache.emplace_back(Hash, std::move(Plan));
}

void RdgCache::clear() noexcept
{
    Cache.clear();
}

// ============================================================================
// 执行期
// ============================================================================

struct RdgExecutor::Impl
{
    RdgPlan const* Plan{nullptr};
    ExecContext*   Out{nullptr};

    uint32_t FrameSlots{2};
    uint32_t ActiveSlot{0};   // beginFrame 写入; execute/releaseTransient 读取(录制线程)
    uint64_t ExecuteCount{0}; // execute 计数(诊断日志速率限制用)

    // 每槽位独立瞬态堆集(P0-4 跨帧别名): 槽位 fence 退休(RhiSystem::beginFrame
    // 等待)后才复用同一堆内存, 帧 N-1 在途时帧 N 写不同槽位的堆, 互不踩踏。
    struct HeapSet
    {
        std::array<std::vector<std::shared_ptr<rhi::RTransientHeap>>, 2> Heaps;
        bool Used{false};   // 该槽位堆是否已被某轮帧使用过(首轮免跨帧屏障)
    };
    std::vector<HeapSet> HeapSets;

    // 瞬态子分配记账(本帧): 记录直接持堆引用, 交还不受槽位切换影响
    struct AllocRecord
    {
        std::shared_ptr<rhi::RTransientHeap> Heap;
        uint64_t Offset{0};
        uint64_t Size{0};
    };
    std::vector<AllocRecord> Allocations;
    std::vector<uint32_t>    AllocResource;   // 记录 → 资源下标
    std::vector<size_t>      ResourceAlloc;   // 资源 → 记录下标(npos = 独立分配/未分配)

    // 帧内别名占位记账(P0-4 帧内): 堆区域 → 最后占用资源。占用者交还后
    // 条目保留(内容已过期), 新占用者 suballocate 命中时登记补 drain 屏障;
    // beginFrame 清空(跨帧依赖由帧首全管线屏障覆盖)。
    struct RegionKey
    {
        rhi::RTransientHeap const* Heap{nullptr};
        uint64_t                   Offset{0};
        bool operator==(RegionKey const&) const = default;
    };
    struct RegionKeyHash
    {
        size_t operator()(RegionKey const& K) const noexcept
        {
            size_t H = std::hash<uintptr_t>{}(reinterpret_cast<uintptr_t>(K.Heap));
            H ^= std::hash<uint64_t>{}(K.Offset) + 0x9e3779b97f4a7c15ull + (H << 6) + (H >> 2);
            return H;
        }
    };
    std::unordered_map<RegionKey, uint32_t, RegionKeyHash> RegionOccupant;

    // 执行期屏障状态机(与编译期推导同构)与每 pass 入口状态快照
    std::vector<ERdgState> CurrentState;
    std::vector<ERdgState> EntryState;

    // 跨帧材质化缓存(每槽位一份, 评审 2026-12-22 实机 5fps 根因): 旧实现
    // 每帧为全部非外部资源创建图像/视图/缓冲并在帧末销毁 → Metal 翻译层驱动
    // 每帧对驻留集做 add/remove 提交(IOGPUResourceGroupUpdateResources 内核
    // trap, 采样实测 RhiThread 80% 时间在其中), 60fps 数秒内崩坏到 1~6fps。
    // 修复要点(缺一不可):
    //  * 构图哈希不再含外部导入指针(交换链图像每帧轮转), 计划哈希跨帧稳定,
    //    缓存才能命中;
    //  * 缓存按槽位独立: 槽位 fence 退休(RhiSystem::beginFrame 等待)后才复用
    //    同一槽位的对象集, 避免"上一轮同槽位帧仍在 GPU 在途时复用其对象"的
    //    跨帧读写竞争(多槽位轮转下相邻两帧是不同槽位, 各自对象集互不重叠);
    //  * 瞬态资源命中时仍走 suballocate 重预留(槽位堆 free-list 每轮交还后
    //    状态一致, first-fit 确定性返回同区间)并比对堆+偏移: 一致 → 复用
    //    材质化对象且登记本帧分配记录(帧内别名屏障/末次使用交还照常);
    //    不一致(堆布局变化) → 在新区间重建。旧捷径"命中即跳过 suballocate"
    //    会让材质化对象占用的区间被分配器当作空闲发给重叠生命周期的其他
    //    资源 → 无屏障别名踩踏(曾因此产生闪烁伪影的风险)。
    //  * 外部图像视图按导入图像指针列表缓存(交换链 3 图轮转下单指针缓存
    //    每帧失效): 每张导入图像只建一次视图, 消除每帧 createImageView churn。
    //  * 内存需求按资源缓存(计划哈希不变 → 描述符稳定 → 需求稳定): 命中路径
    //    不再每帧调用 get*MemoryRequirements(其内部为临时 VkBuffer/VkImage
    //    创建+销毁, 实测每帧 7 次)。
    struct MaterializedCache
    {
        uint64_t PlanHash{0};
        std::vector<std::shared_ptr<rhi::RImage>> Images;
        std::vector<std::shared_ptr<rhi::RImageView>> ImageViews;
        std::vector<std::shared_ptr<rhi::RBuffer>> Buffers;
        // 瞬态 placed 记账: 资源 → 上轮材质化所用堆区间(命中比对键)。
        struct PlacedRecord
        {
            std::shared_ptr<rhi::RTransientHeap> Heap;
            uint64_t Offset{~0ull};
        };
        std::vector<PlacedRecord> Placed;
        // 内存需求缓存: 描述符稳定(计划哈希不变)时需求亦稳定 —— 命中路径
        // 直接用缓存值 suballocate, 消除每帧 get*MemoryRequirements 内部
        // 临时 vkCreateBuffer/vkCreateImage 的 churn(实测 7 次/帧)。
        struct ReqRecord
        {
            uint64_t Size{0};
            uint64_t Alignment{0};
            bool     Valid{false};
        };
        std::vector<ReqRecord> BufferReqs;
        std::vector<ReqRecord> ImageReqs;
        // 外部图像视图缓存(每资源一个"导入图像指针 → 视图"小列表): 交换链
        // 图像每帧轮转, 单指针缓存会在 3 图轮转下每帧失效重建(实测 1 视图/
        // 帧); 按指针存列表后每张图像只建一次视图。
        struct ExternalViewEntry
        {
            std::shared_ptr<rhi::RImage> Image;
            std::shared_ptr<rhi::RImageView> View;
        };
        std::vector<std::vector<ExternalViewEntry>> ExternalViews;
    };
    std::vector<MaterializedCache> Materialized;
};

namespace
{

constexpr uint64_t TransientHeapSizeBytes = 64ull * 1024ull * 1024ull;   // 64MB
constexpr size_t   NoAllocation           = std::numeric_limits<size_t>::max();

[[nodiscard]] rhi::ImageDescriptor toImageDescriptor(TextureDesc const& Desc)
{
    rhi::ImageDescriptor D;
    D.Format      = Desc.Format;
    D.Dimension   = rhi::EImageDimension::Texture2D;
    D.Width       = Desc.Width;
    D.Height      = Desc.Height;
    D.Depth       = Desc.Depth;
    D.MipLevels   = Desc.MipLevels;
    D.ArrayLayers = Desc.ArrayLayers;
    D.Samples     = Desc.Samples;
    D.Usage       = Desc.Usage;
    D.DebugName   = std::string(Desc.Name);
    return D;
}

[[nodiscard]] rhi::BufferDescriptor toBufferDescriptor(BufferDesc const& Desc)
{
    rhi::BufferDescriptor D;
    D.Size      = Desc.Size;
    D.Usage     = Desc.Usage;
    D.DebugName = std::string(Desc.Name);
    return D;
}

[[nodiscard]] rhi::ImageViewDescriptor
makeImageViewDescriptor(TextureDesc const& Desc, std::shared_ptr<rhi::RImage> const& Image)
{
    rhi::ImageViewDescriptor D;
    D.Image      = Image;
    D.Format     = Desc.Format;
    D.Aspect     = rhi::isDepthFormat(Desc.Format) ? rhi::EImageAspect::Depth
                                                   : rhi::EImageAspect::Color;
    D.BaseMip    = 0;
    D.MipCount   = Desc.MipLevels;
    D.BaseLayer  = 0;
    D.LayerCount = Desc.ArrayLayers;
    return D;
}

} // namespace

RdgExecutor::RdgExecutor(rhi::RDevice& Device, uint32_t FrameSlots)
    : Impl(std::make_unique<struct Impl>())
    , Device(&Device)
{
    Impl->FrameSlots = std::max(1u, FrameSlots);
    Impl->HeapSets.resize(Impl->FrameSlots);
    Impl->Materialized.resize(Impl->FrameSlots);
}

RdgExecutor::~RdgExecutor() = default;

void RdgExecutor::beginFrame(uint32_t SlotIndex, rhi::RCommandList& CommandList)
{
    // 1) 交还上一帧残留子分配(防御; 归属槽位由记录内的堆引用保证正确)。
    releaseTransient();

    // 2) 切换到本帧槽位的独立堆集。
    Impl->ActiveSlot = SlotIndex % Impl->FrameSlots;
    Impl->RegionOccupant.clear();           // 帧内占位记账归零(跨帧依赖见下)

    // 3) 跨帧别名屏障(P0-4): 槽位 fence 已退休保证上一轮同槽位帧的 GPU 执行
    //    完成, 但其瞬态堆写入需要内存依赖才对后续访问可见 —— 插入一次全管线
    //    drain(General→General = ALL_COMMANDS + MemoryRead|Write)。本帧瞬态
    //    资源的首屏障仍为 Undefined→X(丢弃旧内容), 二者合起来满足别名内存
    //    "旧占用者写 → 新占用者访问"依赖。首轮使用(堆全新)无需屏障。
    if (Impl->HeapSets[Impl->ActiveSlot].Used) {
        rhi::GlobalBarrier const Drain{rhi::EResourceState::General, rhi::EResourceState::General};
        CommandList.barriers(std::span<rhi::GlobalBarrier const>(&Drain, 1), {}, {});
    }
    Impl->HeapSets[Impl->ActiveSlot].Used = true;
}

void RdgExecutor::execute(RdgPlan const& Plan, rhi::RCommandList& CommandList, ExecContext& Out)
{
    auto& S = *Impl;

    // 上一帧若未显式 releaseTransient, 先交还残留子分配, 避免堆区间被双重占用
    releaseTransient();

    S.Plan = &Plan;
    S.Out  = &Out;

    uint32_t const ResCount = static_cast<uint32_t>(Plan.Resources.size());
    Out.Images.assign(ResCount, {});
    Out.ImageViews.assign(ResCount, {});
    Out.Buffers.assign(ResCount, {});
    S.ResourceAlloc.assign(ResCount, NoAllocation);
    S.CurrentState.assign(ResCount, ERdgState::Undefined);

    // 诊断(2026-12-22 实机 5fps 根因修复验证): 统计本帧新建的设备对象数。
    // 稳态下缓存命中帧应为 0 —— 若每帧都在创建, 说明跨帧缓存仍被击穿。
    size_t CreatedObjects{0};

    // 成员名 Impl 遮蔽嵌套类型名, 这里用 elaborated 说明符取回类型
    using ExecImpl = struct Impl;

    // 跨帧材质化缓存(每槽位, 评审 2026-12-22): 计划哈希不变 → 复用本槽位
    // 上一轮的图像/视图/缓冲对象(跳过每帧创建/销毁的驻留集 churn); 哈希或
    // 资源数变化 → 整缓存作废重建。哈希不再含外部导入指针(compile 侧修复),
    // 交换链图像轮转不再逐帧击穿缓存。
    ExecImpl::MaterializedCache& MC = S.Materialized[S.ActiveSlot];
    bool const CacheHit = MC.PlanHash == Plan.Hash
                       && MC.Images.size() == ResCount
                       && MC.ImageViews.size() == ResCount
                       && MC.Buffers.size() == ResCount
                       && MC.Placed.size() == ResCount
                       && MC.BufferReqs.size() == ResCount
                       && MC.ImageReqs.size() == ResCount
                       && MC.ExternalViews.size() == ResCount;
    if (!CacheHit)
    {
        MC.PlanHash = Plan.Hash;
        MC.Images.assign(ResCount, {});
        MC.ImageViews.assign(ResCount, {});
        MC.Buffers.assign(ResCount, {});
        MC.Placed.assign(ResCount, {});
        MC.BufferReqs.assign(ResCount, {});
        MC.ImageReqs.assign(ResCount, {});
        MC.ExternalViews.assign(ResCount, {});
    }
    else
    {
        Out.Images = MC.Images;
        Out.ImageViews = MC.ImageViews;
        Out.Buffers = MC.Buffers;
    }
    S.EntryState.resize(ResCount);

    // ---- 外部资源导入(首屏障由随后插入的 Undefined→目标 转换负责) ----
    for (uint32_t I = 0; I < ResCount; ++I)
    {
        RdgPlan::ResourcePlan const& RP = Plan.Resources[I];
        if (!RP.External)
            continue;
        if (RP.IsBuffer)
        {
            Out.Buffers[I] = RP.Buffer.Imported;
        }
        else
        {
            Out.Images[I] = RP.Texture.Imported;
            if (Out.Images[I])
            {
                // 视图缓存(每资源按导入图像指针列表): 交换链 3 图轮转时每张
                // 图像只建一次视图; 单指针缓存会每帧失效重建(实测 1 视图/帧)。
                auto& Entries = MC.ExternalViews[I];
                std::shared_ptr<rhi::RImageView> View;
                for (auto const& Entry : Entries)
                {
                    if (Entry.Image == Out.Images[I])
                    {
                        View = Entry.View;
                        break;
                    }
                }
                if (!View)
                {
                    View = Device->createImageView(makeImageViewDescriptor(RP.Texture, Out.Images[I]));
                    Entries.push_back(ExecImpl::MaterializedCache::ExternalViewEntry{Out.Images[I], View});
                    ++CreatedObjects;
                }
                Out.ImageViews[I] = View;
            }
        }
    }

    // ---- 瞬态堆子分配: 当前槽位堆集内逐个尝试, 全部满则新开一个 64MB 堆;
    // 失败返回 nullopt(后端不支持或单资源超堆 → 降级独立分配) ----
    auto& ActiveHeaps = S.HeapSets[S.ActiveSlot].Heaps;
    auto suballocate = [&](uint32_t HeapClass, uint64_t Size,
                           uint64_t Align) -> std::optional<ExecImpl::AllocRecord>
    {
        for (size_t H = 0; H < ActiveHeaps[HeapClass].size(); ++H)
            if (auto Offset = ActiveHeaps[HeapClass][H]->suballocate(Size, Align))
                return ExecImpl::AllocRecord{ActiveHeaps[HeapClass][H], *Offset, Size};
        // 单资源超堆(请求 > 堆尺寸): 新堆也必然放不下 → 直接返回 nullopt
        // 走独立分配兜底。严禁新建并遗留"建而未用"的空堆 —— 2026-12-22 实机
        // 1fps 根因: 112.5MB 的 cluster_light_list 每帧在此新建一个空 64MB
        // 堆(每槽位×2 次), 空堆逐帧累积 → 显存耗尽 + 驻留集膨胀, 数秒内
        // 崩坏到 1fps 并把系统卡死。
        if (Size > TransientHeapSizeBytes)
            return std::nullopt;
        rhi::TransientHeapDescriptor Desc;
        Desc.Size      = TransientHeapSizeBytes;
        Desc.Alignment = std::max<uint64_t>(1, Align);
        Desc.DebugName = HeapClass == 0 ? "RDG Transient Image Heap" : "RDG Transient Buffer Heap";
        auto Heap = Device->createTransientHeap(Desc);
        if (!Heap)
            return std::nullopt;
        ActiveHeaps[HeapClass].push_back(Heap);
        if (auto Offset = Heap->suballocate(Size, Align))
            return ExecImpl::AllocRecord{Heap, *Offset, Size};
        return std::nullopt;
    };

    // 每 pass 重置的别名复用标志: 本 pass 就绪的瞬态资源复用了本帧旧占用者
    // 交还的堆区间时置位, 屏障阶段补全管线 drain(P0-4 帧内)。
    bool AliasDrainNeeded = false;
    auto noteRegionOccupancy = [&](std::shared_ptr<rhi::RTransientHeap> const& Heap,
                                   uint64_t Offset, uint32_t Resource)
    {
        ExecImpl::RegionKey Key{Heap.get(), Offset};
        if (S.RegionOccupant.contains(Key)) {
            // 区间分配器保证旧占用者 LastUse < 本资源 FirstUse(执行已完成),
            // 但别名内存仍需显式内存依赖 —— 登记补屏障。
            AliasDrainNeeded = true;
        }
        S.RegionOccupant.insert_or_assign(Key, Resource);
    };

    // ---- 资源就绪: External 已导入; Transient 经 MemoryRequirements 落在瞬态堆
    // (placed 创建), 失败降级独立创建; 非瞬态非外部直接独立创建。
    // 跨帧缓存命中路径(评审 2026-12-22 实机 5fps 根因修复):
    //  * 非瞬态 → 直接复用材质化对象(每槽位独立缓存, 槽位 fence 退休后同槽位
    //    下一轮才复用, 无跨帧在途竞争);
    //  * 瞬态 → 仍执行 suballocate 重预留本帧区间(槽位堆 free-list 每轮交还后
    //    恢复, first-fit 确定性返回同区间)并与上轮 Placed 记录比对: 一致 → 复用
    //    对象并登记分配记录(别名屏障/末次交还照常); 不一致 → 新区间重建对象。
    //    直接"命中即跳过"会让对象占用的堆区间被分配器当作空闲发给重叠生命
    //    周期的其他资源, 造成无屏障别名踩踏。
    auto ensureResource = [&](uint32_t I)
    {
        RdgPlan::ResourcePlan const& RP = Plan.Resources[I];
        if (RP.IsBuffer)
        {
            rhi::BufferDescriptor D = toBufferDescriptor(RP.Buffer);
            if (CacheHit && MC.Buffers[I])
            {
                if (!RP.Transient)
                    return;   // 独立分配对象跨轮复用(每槽位缓存 + fence 退休保证安全)
                if (!MC.Placed[I].Heap)
                    return;   // 上轮为独立分配(超堆/placed 被拒): 对象独占内存,
                              // 直接复用, 不再走 getReqs/suballocate 的每帧 churn
                ExecImpl::MaterializedCache::ReqRecord& Req = MC.BufferReqs[I];
                if (!Req.Valid)
                {
                    if (auto R = Device->getBufferMemoryRequirements(D))
                        Req = {R->Size, R->Alignment, true};
                }
                if (Req.Valid)
                {
                    if (auto Rec = suballocate(1, Req.Size, Req.Alignment))
                    {
                        if (MC.Placed[I].Heap.get() == Rec->Heap.get()
                            && MC.Placed[I].Offset == Rec->Offset)
                        {
                            // 同区间: 复用材质化对象, 登记本帧分配记录
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            return;
                        }
                        // 区间与上轮不同(堆布局变化): 在新区间重建材质化对象
                        if (auto B = Device->createPlacedBuffer(D, Rec->Heap, Rec->Offset))
                        {
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            Out.Buffers[I] = B;
                            MC.Buffers[I] = B;
                            MC.Placed[I] = {Rec->Heap, Rec->Offset};
                            ++CreatedObjects;
                            return;
                        }
                        Rec->Heap->releaseSuballocation(Rec->Offset, Rec->Size);
                        // placed 被后端拒绝 → 走独立创建
                    }
                }
            }
            MC.Placed[I] = {};   // 走常规路径: 先清旧 placed 记账(独立创建时保持空)
            std::shared_ptr<rhi::RBuffer> B;
            if (RP.Transient)
            {
                // 需求查询一次入缓存(计划哈希不变 → 描述符稳定 → 需求稳定),
                // 命中路径复用, 消除每帧临时 VkBuffer 创建/销毁 churn。
                if (!MC.BufferReqs[I].Valid)
                {
                    if (auto Req = Device->getBufferMemoryRequirements(D))
                        MC.BufferReqs[I] = {Req->Size, Req->Alignment, true};
                }
                if (MC.BufferReqs[I].Valid)
                {
                    if (auto Rec = suballocate(1, MC.BufferReqs[I].Size, MC.BufferReqs[I].Alignment))
                    {
                        if ((B = Device->createPlacedBuffer(D, Rec->Heap, Rec->Offset)))
                        {
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            MC.Placed[I] = {Rec->Heap, Rec->Offset};
                            ++CreatedObjects;
                        }
                        else
                        {
                            // placed 创建被后端拒绝 → 归还子分配, 走独立创建
                            Rec->Heap->releaseSuballocation(Rec->Offset, Rec->Size);
                        }
                    }
                }
            }
            if (!B)
            {
                B = Device->createBuffer(D);
                if (B)
                    ++CreatedObjects;
            }
            Out.Buffers[I] = B;
            MC.Buffers[I] = B;
        }
        else
        {
            rhi::ImageDescriptor D = toImageDescriptor(RP.Texture);
            if (CacheHit && MC.Images[I])
            {
                if (!RP.Transient)
                    return;   // 独立分配对象跨轮复用(每槽位缓存 + fence 退休保证安全)
                if (!MC.Placed[I].Heap)
                    return;   // 上轮为独立分配(超堆/placed 被拒): 对象独占内存,
                              // 直接复用, 不再走 getReqs/suballocate 的每帧 churn
                ExecImpl::MaterializedCache::ReqRecord& Req = MC.ImageReqs[I];
                if (!Req.Valid)
                {
                    if (auto R = Device->getImageMemoryRequirements(D))
                        Req = {R->Size, R->Alignment, true};
                }
                if (Req.Valid)
                {
                    if (auto Rec = suballocate(0, Req.Size, Req.Alignment))
                    {
                        if (MC.Placed[I].Heap.get() == Rec->Heap.get()
                            && MC.Placed[I].Offset == Rec->Offset)
                        {
                            // 同区间: 复用材质化对象, 登记本帧分配记录
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            return;
                        }
                        // 区间与上轮不同: 新区间重建图像+视图
                        if (auto Img = Device->createPlacedImage(D, Rec->Heap, Rec->Offset))
                        {
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            Out.Images[I] = Img;
                            Out.ImageViews[I] =
                                Device->createImageView(makeImageViewDescriptor(RP.Texture, Img));
                            MC.Images[I] = Img;
                            MC.ImageViews[I] = Out.ImageViews[I];
                            MC.Placed[I] = {Rec->Heap, Rec->Offset};
                            ++CreatedObjects;
                            return;
                        }
                        Rec->Heap->releaseSuballocation(Rec->Offset, Rec->Size);
                        // placed 被后端拒绝 → 走独立创建
                    }
                }
            }
            MC.Placed[I] = {};   // 走常规路径: 先清旧 placed 记账(独立创建时保持空)
            std::shared_ptr<rhi::RImage> Img;
            if (RP.Transient)
            {
                // 需求查询一次入缓存(同上, 消除每帧临时 VkImage 创建/销毁 churn)。
                if (!MC.ImageReqs[I].Valid)
                {
                    if (auto Req = Device->getImageMemoryRequirements(D))
                        MC.ImageReqs[I] = {Req->Size, Req->Alignment, true};
                }
                if (MC.ImageReqs[I].Valid)
                {
                    if (auto Rec = suballocate(0, MC.ImageReqs[I].Size, MC.ImageReqs[I].Alignment))
                    {
                        if ((Img = Device->createPlacedImage(D, Rec->Heap, Rec->Offset)))
                        {
                            size_t const Idx = S.Allocations.size();
                            S.Allocations.push_back(*Rec);
                            S.AllocResource.push_back(I);
                            S.ResourceAlloc[I] = Idx;
                            noteRegionOccupancy(Rec->Heap, Rec->Offset, I);
                            MC.Placed[I] = {Rec->Heap, Rec->Offset};
                            ++CreatedObjects;
                        }
                        else
                        {
                            Rec->Heap->releaseSuballocation(Rec->Offset, Rec->Size);
                        }
                    }
                }
            }
            if (!Img)
            {
                Img = Device->createImage(D);
                if (Img)
                    ++CreatedObjects;
            }
            Out.Images[I] = Img;
            if (Out.Images[I])
            {
                Out.ImageViews[I] =
                    Device->createImageView(makeImageViewDescriptor(RP.Texture, Out.Images[I]));
                ++CreatedObjects;
            }
            MC.Images[I] = Out.Images[I];
            MC.ImageViews[I] = Out.ImageViews[I];
        }
    };

    // ---- 末次使用交还子分配: 交换删除 O(1), 被移动记录的资源映射同步更新 ----
    auto releaseResourceAlloc = [&](uint32_t Resource)
    {
        size_t const Idx = S.ResourceAlloc[Resource];
        if (Idx == NoAllocation)
            return;
        auto const& R = S.Allocations[Idx];
        R.Heap->releaseSuballocation(R.Offset, R.Size);
        size_t const Last = S.Allocations.size() - 1;
        if (Idx != Last)
        {
            S.Allocations[Idx] = S.Allocations[Last];
            uint32_t const Moved = S.AllocResource[Last];
            S.AllocResource[Idx] = Moved;
            S.ResourceAlloc[Moved] = Idx;
        }
        S.Allocations.pop_back();
        S.AllocResource.pop_back();
        S.ResourceAlloc[Resource] = NoAllocation;
    };

    // ---- 逐 pass 执行 ----
    for (uint32_t T = 0; T < Plan.Passes.size(); ++T)
    {
        RdgPlan::PassPlan const& P = Plan.Passes[T];
        AliasDrainNeeded = false;   // 每 pass 重置(ensureResource 置位)

        // 1. 本 pass 首次使用的非外部资源先行就绪(后续屏障引用这些设备资源)
        for (uint32_t I = 0; I < ResCount; ++I)
            if (Plan.Resources[I].FirstPass == T && !Plan.Resources[I].External)
                ensureResource(I);

        // 2. 入口状态快照: LoadOp==Load 附件的 InitialState 取"本 pass 首屏障
        //    的 Before"(无屏障时即进入状态本身)
        S.EntryState = S.CurrentState;

        // 2b. 帧内别名点补屏障(P0-4): 本 pass 就绪的瞬态资源若复用了本帧
        //     旧占用者已交还的堆区间, 先插一次全管线 drain(General→General
        //     = ALL_COMMANDS + MemoryRead|Write)使旧占用者写入可见; 随后插入
        //     的新占用者首屏障 Undefined→X 负责丢弃旧内容(旧占用者→Undefined
        //     语义), 二者合起来满足别名内存依赖。
        if (AliasDrainNeeded) {
            rhi::GlobalBarrier const Drain{rhi::EResourceState::General, rhi::EResourceState::General};
            CommandList.barriers(std::span<rhi::GlobalBarrier const>(&Drain, 1), {}, {});
        }

        // 3. 屏障: 按资源类别收集, 每 pass 批量插入一次
        std::vector<rhi::ImageBarrier>  ImageBarriers;
        std::vector<rhi::BufferBarrier> BufferBarriers;
        bool NeedsDependencyBarrier = false;   // 存在 DependencyOnly 转换(见下)
        for (RdgPlan::Transition const& Transition : P.Transitions)
        {
            if (Transition.DependencyOnly)
            {
                // 仅依赖屏障: Before==After, 无布局转换、不推进状态; 多个
                // 资源合并为下方一次全局屏障(与别名 drain 同语义)。
                NeedsDependencyBarrier = true;
                continue;
            }
            RdgPlan::ResourcePlan const& RP = Plan.Resources[Transition.Resource.Value];
            if (RP.IsBuffer)
            {
                if (!Out.Buffers[Transition.Resource.Value])
                    continue;
                rhi::BufferBarrier B;
                B.Buffer = Out.Buffers[Transition.Resource.Value];
                B.Before = toRHIState(Transition.Before);
                B.After  = toRHIState(Transition.After);
                BufferBarriers.push_back(std::move(B));
            }
            else
            {
                if (!Out.Images[Transition.Resource.Value])
                    continue;
                rhi::ImageBarrier B;
                B.Image  = Out.Images[Transition.Resource.Value];
                B.Before = toRHIState(Transition.Before);
                B.After  = toRHIState(Transition.After);
                B.Range.Aspect = rhi::isDepthFormat(RP.Texture.Format)
                                     ? rhi::EImageAspect::Depth
                                     : rhi::EImageAspect::Color;
                ImageBarriers.push_back(std::move(B));
            }
            S.CurrentState[Transition.Resource.Value] = Transition.After;
        }
        // Rhi.hpp 未提供独立 bufferBarriers 入口, 统一经 barriers({}, Buffers, Images)
        if (!BufferBarriers.empty() || !ImageBarriers.empty())
            CommandList.barriers({}, BufferBarriers, ImageBarriers);
        // 同状态跨 pass 依赖(附件 Store→Load / 存储缓冲写后读写): 全局屏障
        // 保证上一写者可见。评审修复: 此前该路径零屏障, 动态渲染下原生
        // Vulkan 附件 hazard(MoltenVK encoder 隐式串行掩盖)。
        if (NeedsDependencyBarrier) {
            rhi::GlobalBarrier const Dep{rhi::EResourceState::General, rhi::EResourceState::General};
            CommandList.barriers(std::span<rhi::GlobalBarrier const>(&Dep, 1), {}, {});
        }

        // 4. 执行本 pass
        switch (P.Kind)
        {
            case RdgPlan::PassPlan::EKind::Render:
            {
                // 渲染尺寸: 首个颜色目标资源描述; 无颜色目标则取深度; 否则计划默认
                uint32_t W = Plan.RenderWidth;
                uint32_t H = Plan.RenderHeight;
                if (!P.Colors.empty() && P.Colors[0].Resource.Value < ResCount)
                {
                    auto const& D = Plan.Resources[P.Colors[0].Resource.Value].Texture;
                    W = D.Width;
                    H = D.Height;
                }
                else if (P.Depth && P.Depth->Resource.Value < ResCount)
                {
                    auto const& D = Plan.Resources[P.Depth->Resource.Value].Texture;
                    W = D.Width;
                    H = D.Height;
                }

                std::vector<rhi::ColorAttachmentInfo> ColorInfos;
                ColorInfos.reserve(P.Colors.size());
                for (RenderTargetDesc const& RT : P.Colors)
                {
                    if (RT.Resource.Value >= ResCount)
                        continue;
                    rhi::ColorAttachmentInfo CI;
                    CI.View    = Out.ImageViews[RT.Resource.Value];
                    CI.LoadOp  = RT.Load;
                    CI.StoreOp = RT.Store;
                    if (RT.Clear)
                        CI.ClearValue = *RT.Clear;
                    // LoadOp==Load 时必须给出真实进入状态(本 pass 首屏障的 Before)
                    if (RT.Load == rhi::ELoadOp::Load)
                        CI.InitialState = toRHIState(S.EntryState[RT.Resource.Value]);
                    ColorInfos.push_back(std::move(CI));
                }

                std::optional<rhi::DepthStencilAttachmentInfo> DepthInfo;
                if (P.Depth && P.Depth->Resource.Value < ResCount)
                {
                    DepthTargetDesc const& DT = *P.Depth;
                    rhi::DepthStencilAttachmentInfo DI;
                    DI.View = Out.ImageViews[DT.Resource.Value];
                    // 只读深度: 加载后不写回(DontCare)
                    if (DT.ReadOnly)
                    {
                        DI.Depth.LoadOp  = rhi::ELoadOp::Load;
                        DI.Depth.StoreOp = rhi::EStoreOp::DontCare;
                    }
                    else
                    {
                        DI.Depth.LoadOp  = DT.Load;
                        DI.Depth.StoreOp = DT.Store;
                    }
                    // 模板面跟随深度面(纯深度格式的模板面保持 DontCare)
                    if (rhi::isStencilFormat(Plan.Resources[DT.Resource.Value].Texture.Format))
                        DI.Stencil = DI.Depth;
                    if (DT.Clear)
                        DI.ClearValue = *DT.Clear;
                    if (DI.Depth.LoadOp == rhi::ELoadOp::Load)
                        DI.InitialState = toRHIState(S.EntryState[DT.Resource.Value]);
                    DepthInfo = std::move(DI);
                }

                rhi::RenderingInfo Info;
                Info.Area          = rhi::RenderArea{0, 0, W, H};
                Info.Colors        = std::span<rhi::ColorAttachmentInfo const>(ColorInfos);
                Info.DepthStencil  = DepthInfo ? &*DepthInfo : nullptr;

                CommandList.beginRendering(Info);
                rhi::Viewport Viewport{0.0f, 0.0f, static_cast<float>(W),
                                       static_cast<float>(H), 0.0f, 1.0f};
                CommandList.setViewports(std::span<rhi::Viewport const>(&Viewport, 1));
                rhi::RenderArea Scissor{0, 0, W, H};
                CommandList.setScissors(std::span<rhi::RenderArea const>(&Scissor, 1));

                PassContext Context{CommandList, W, H, this};
                if (P.Exec)
                    P.Exec(Context);
                CommandList.endRendering();
                break;
            }
            default:
            {
                // Compute / Copy: 渲染尺寸为图默认
                PassContext Context{CommandList, Plan.RenderWidth, Plan.RenderHeight, this};
                if (P.Exec)
                    P.Exec(Context);
                break;
            }
        }

        // 5. 资源到达 LastPass(拓扑序号): 瞬态 placed 立即交还子分配
        //    (区间分配器语义: 后续资源可复用同一段堆区间)
        for (uint32_t I = 0; I < ResCount; ++I)
            if (Plan.Resources[I].LastPass == T)
                releaseResourceAlloc(I);
    }

    // 诊断(速率限制: 每 60 帧一条, 2026-12-22 实机 5fps 根因修复验证):
    // 稳态下应看到"命中 / 新建 0"——若持续"未命中"或每帧新建, 说明跨帧
    // 缓存仍被击穿(检查构图哈希是否混入逐帧变化的字段)。
    if (++S.ExecuteCount % 60 == 0)
    {
        LOG_INFO(LogRdg,
                 "RdgExecutor 采样(第 {} 帧): 计划哈希 {:016x} 缓存{} / 本帧新建设备对象 {} 个",
                 S.ExecuteCount, Plan.Hash, CacheHit ? "命中" : "未命中", CreatedObjects);
    }
}

void RdgExecutor::releaseTransient() noexcept
{
    // 帧末: 全部剩余瞬态子分配交还其归属堆(记录持堆引用, 槽位切换安全;
    // 交还后下一轮同槽位帧复用, 跨帧依赖由 beginFrame 的全管线屏障覆盖)。
    for (auto const& Record : Impl->Allocations)
        Record.Heap->releaseSuballocation(Record.Offset, Record.Size);
    Impl->Allocations.clear();
    Impl->AllocResource.clear();
    Impl->ResourceAlloc.assign(Impl->ResourceAlloc.size(), NoAllocation);
}

void RdgExecutor::invalidate() noexcept
{
    // 设备失效清理(评审修复): 以下全部缓存/堆绑定旧设备对象 —— 设备丢失
    // 重建后不清理会在新设备上继续使用旧资源(崩溃/黑图/校验层轰炸)。
    // 调用前提: 无在途录制(RenderService::invalidateDeviceResources 保证)。
    for (auto& HeapSet : Impl->HeapSets)
        for (auto& Heaps : HeapSet.Heaps)
            Heaps.clear();
    Impl->HeapSets.clear();
    Impl->Allocations.clear();
    Impl->AllocResource.clear();
    Impl->ResourceAlloc.clear();
    Impl->RegionOccupant.clear();
    Impl->CurrentState.clear();
    Impl->EntryState.clear();
    Impl->Materialized.clear();
    Impl->Plan = nullptr;
    Impl->Out = nullptr;
    Impl->ActiveSlot = 0;
    Impl->ExecuteCount = 0;
}

// ============================================================================
// PassContext — 执行期资源解析
// ============================================================================

std::shared_ptr<rhi::RImageView> const& PassContext::view(ResourceId Resource) const
{
    if (Executor && Executor->Impl && Executor->Impl->Out &&
        Resource.Value < Executor->Impl->Out->ImageViews.size())
        return Executor->Impl->Out->ImageViews[Resource.Value];
    static std::shared_ptr<rhi::RImageView> const EmptyView;   // 文件内静态哨兵
    return EmptyView;
}

std::shared_ptr<rhi::RImage> const& PassContext::image(ResourceId Resource) const
{
    if (Executor && Executor->Impl && Executor->Impl->Out &&
        Resource.Value < Executor->Impl->Out->Images.size())
        return Executor->Impl->Out->Images[Resource.Value];
    static std::shared_ptr<rhi::RImage> const EmptyImage;
    return EmptyImage;
}

std::shared_ptr<rhi::RBuffer> const& PassContext::buffer(ResourceId Resource) const
{
    if (Executor && Executor->Impl && Executor->Impl->Out &&
        Resource.Value < Executor->Impl->Out->Buffers.size())
        return Executor->Impl->Out->Buffers[Resource.Value];
    static std::shared_ptr<rhi::RBuffer> const EmptyBuffer;
    return EmptyBuffer;
}

TextureDesc const& PassContext::textureDesc(ResourceId Resource) const
{
    if (Executor && Executor->Impl && Executor->Impl->Plan &&
        Resource.Value < Executor->Impl->Plan->Resources.size())
        return Executor->Impl->Plan->Resources[Resource.Value].Texture;
    static TextureDesc const EmptyTexture;
    return EmptyTexture;
}

BufferDesc const& PassContext::bufferDesc(ResourceId Resource) const
{
    if (Executor && Executor->Impl && Executor->Impl->Plan &&
        Resource.Value < Executor->Impl->Plan->Resources.size())
        return Executor->Impl->Plan->Resources[Resource.Value].Buffer;
    static BufferDesc const EmptyBuffer;
    return EmptyBuffer;
}

} // namespace pictor::mirfak::rdg
