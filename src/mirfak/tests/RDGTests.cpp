// ============================================================================
// RDGTests.cpp — mirfak RDG 帧图子系统 CPU 单测(零 GPU 依赖)
// ============================================================================
//
// 覆盖清单(与实现规格一一对应):
//   1. 拓扑:   三条链合并成一张图, 断言保留 pass 序满足全部依赖边
//   2. 依赖:   RAW / WAR / WAW 各自产生正确顺序; 读→读无约束(声明序)
//   3. 裁剪:   无人消费的临时链被裁; 无 External 资源的图整图保留
//   4. 别名:   生命周期不重叠 → 同偏移; 重叠 → 不同偏移; 缓冲/图像分堆
//   5. 屏障:   写→读跨 pass 转换; 连续只读无转换; 同 pass 读写合并取写态
//   6. 缓存:   同一构图两次编译命中缓存; 不同图名哈希不同
//   7. 附件:   addRenderPass 自动生成颜色/深度写访问并覆盖资源生命周期
//
// 全部用例只经声明期 + compile(纯 CPU), 不构造 RDevice、不执行命令.

#include "TestFramework.h"

#include <mirfak/rdg/RDG.hpp>

#include <array>
#include <optional>
#include <span>
#include <string_view>

using namespace pictor::mirfak::rdg;
namespace rhi = pictor::rhi;

namespace
{
    // 辅助: 计划中按名字定位 pass 的拓扑序号(不存在返回 -1).
    int topoIndexOf(RdgPlan const& Plan, std::string_view Name)
    {
        for (size_t I = 0; I < Plan.Passes.size(); ++I)
            if (Plan.Passes[I].Name == Name)
                return static_cast<int>(I);
        return -1;
    }

    // 辅助: 断言 Before 在 After 之前(两 pass 均须存在于计划中).
    void checkOrdered(RdgPlan const& Plan, std::string_view Before, std::string_view After)
    {
        int const BeforeIndex = topoIndexOf(Plan, Before);
        int const AfterIndex  = topoIndexOf(Plan, After);
        PICTOR_CHECK(BeforeIndex >= 0);
        PICTOR_CHECK(AfterIndex >= 0);
        PICTOR_CHECK_LT(BeforeIndex, AfterIndex);
    }

    // 辅助: 在 pass 计划中查找某资源的首条转换.
    RdgPlan::Transition const* findTransition(RdgPlan::PassPlan const& Pass, ResourceId Resource)
    {
        for (RdgPlan::Transition const& T : Pass.Transitions)
            if (T.Resource == Resource)
                return &T;
        return nullptr;
    }

    // 辅助: 统计某 pass 计划中某资源的转换条数.
    int countTransitions(RdgPlan::PassPlan const& Pass, ResourceId Resource)
    {
        int Count = 0;
        for (RdgPlan::Transition const& T : Pass.Transitions)
            if (T.Resource == Resource)
                ++Count;
        return Count;
    }

    // 空回调(测试不执行 pass 本体).
    void noop(PassContext&) {}
} // namespace

// ============================================================================
// 1. 拓扑
// ============================================================================

PICTOR_TEST_CASE(RDG_TopologyOrder)
{
    // 三条链 A→B→C、D→E、F(独立) 合并成一张图
    RDG G("topo");
    auto T1 = G.createTexture({});
    auto T2 = G.createTexture({});
    auto T3 = G.createTexture({});

    G.write(T1, ERdgState::StorageBuffer);
    (void)G.addComputePass("A", noop);
    G.read(T1, ERdgState::ShaderReadOnly);
    G.write(T2, ERdgState::StorageBuffer);
    (void)G.addComputePass("B", noop);
    G.read(T2, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("C", noop);

    G.write(T3, ERdgState::StorageBuffer);
    (void)G.addComputePass("D", noop);
    G.read(T3, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("E", noop);

    (void)G.addComputePass("F", noop);

    // 跨队列边: 单队列下编译期忽略, 仅验证 API 可用且不改变拓扑
    G.addQueueSync(PassId{0}, PassId{1});

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    PICTOR_CHECK_EQ(Plan.Passes.size(), 6u);
    PICTOR_CHECK_EQ(Plan.CulledPasses.size(), 0u);
    checkOrdered(Plan, "A", "B");
    checkOrdered(Plan, "B", "C");
    checkOrdered(Plan, "D", "E");
    // 独立 pass F 保留且不影响其余
    PICTOR_CHECK(topoIndexOf(Plan, "F") >= 0);
}

// ============================================================================
// 2. RAW / WAR / WAW
// ============================================================================

PICTOR_TEST_CASE(RDG_Hazards)
{
    RDG G("hazards");
    auto R1 = G.createTexture({});
    auto R2 = G.createTexture({});
    auto R3 = G.createTexture({});
    auto R4 = G.createTexture({});

    // RAW: 写 → 读
    G.write(R1, ERdgState::StorageBuffer);
    (void)G.addComputePass("WriteR1", noop);
    G.read(R1, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadR1", noop);

    // WAR: 读 → 写
    G.read(R2, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadR2", noop);
    G.write(R2, ERdgState::StorageBuffer);
    (void)G.addComputePass("WriteR2", noop);

    // WAW: 写 → 写
    G.write(R3, ERdgState::StorageBuffer);
    (void)G.addComputePass("WriteR3A", noop);
    G.write(R3, ERdgState::StorageBuffer);
    (void)G.addComputePass("WriteR3B", noop);

    // 读 → 读: 无约束, 保持声明序
    G.read(R4, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadR4A", noop);
    G.read(R4, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadR4B", noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    PICTOR_CHECK_EQ(Plan.Passes.size(), 8u);
    checkOrdered(Plan, "WriteR1", "ReadR1");
    checkOrdered(Plan, "ReadR2", "WriteR2");
    checkOrdered(Plan, "WriteR3A", "WriteR3B");
    checkOrdered(Plan, "ReadR4A", "ReadR4B");
}

// ============================================================================
// 3. 裁剪
// ============================================================================

PICTOR_TEST_CASE(RDG_Culling)
{
    RDG G("cull");
    TextureDesc ExtDesc;
    ExtDesc.Transient = false;
    ExtDesc.External  = true;
    auto ExtTex = G.createTexture(ExtDesc);

    // 写外部纹理的生产者(汇)
    G.write(ExtTex, ERdgState::ColorAttachment);
    (void)G.addRenderPass("WriteExternal", {}, std::nullopt, noop);
    // 读外部纹理的消费者(根)
    G.read(ExtTex, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadExternal", noop);

    // 无人消费的临时链: 生产者 → 中间 → 消费者, 应整体被裁
    auto TmpA = G.createTexture({});
    auto TmpB = G.createTexture({});
    G.write(TmpA, ERdgState::StorageBuffer);
    (void)G.addComputePass("DanglingProducer", noop);
    G.read(TmpA, ERdgState::ShaderReadOnly);
    G.write(TmpB, ERdgState::StorageBuffer);
    (void)G.addComputePass("DanglingMiddle", noop);
    G.read(TmpB, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("DanglingConsumer", noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    // 仅保留外部链; 临时链三个 pass 全部进 CulledPasses 且不在 Passes 中
    PICTOR_CHECK_EQ(Plan.Passes.size(), 2u);
    PICTOR_CHECK_EQ(Plan.CulledPasses.size(), 3u);
    PICTOR_CHECK(topoIndexOf(Plan, "WriteExternal") >= 0);
    PICTOR_CHECK(topoIndexOf(Plan, "ReadExternal") >= 0);
    PICTOR_CHECK_EQ(topoIndexOf(Plan, "DanglingProducer"), -1);
    PICTOR_CHECK_EQ(topoIndexOf(Plan, "DanglingMiddle"), -1);
    PICTOR_CHECK_EQ(topoIndexOf(Plan, "DanglingConsumer"), -1);
    checkOrdered(Plan, "WriteExternal", "ReadExternal");

    // 被裁 pass 独用的资源生命周期无效(保留 pass 集合上无使用)
    PICTOR_CHECK_EQ(Plan.Resources[TmpA.Value].FirstPass, InvalidId);
    PICTOR_CHECK_EQ(Plan.Resources[TmpB.Value].LastPass, InvalidId);
    // 外部资源生命周期覆盖保留链
    PICTOR_CHECK_EQ(Plan.Resources[ExtTex.Value].FirstPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[ExtTex.Value].LastPass, 1u);
}

PICTOR_TEST_CASE(RDG_NoExternalKeepsAll)
{
    // 无任何 External 资源的图不裁剪
    RDG G("noext");
    auto T = G.createTexture({});
    G.write(T, ERdgState::StorageBuffer);
    (void)G.addComputePass("Producer", noop);
    G.read(T, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("Consumer", noop);
    (void)G.addComputePass("Standalone", noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    PICTOR_CHECK_EQ(Plan.Passes.size(), 3u);
    PICTOR_CHECK_EQ(Plan.CulledPasses.size(), 0u);
    checkOrdered(Plan, "Producer", "Consumer");
}

// ============================================================================
// 4. 别名
// ============================================================================

PICTOR_TEST_CASE(RDG_Aliasing)
{
    RDG G("alias");
    auto T1 = G.createTexture({});
    auto T2 = G.createTexture({});
    auto T3 = G.createTexture({});
    auto T4 = G.createTexture({});
    auto T5 = G.createTexture({});
    BufferDesc BDesc;
    BDesc.Size = 256;
    auto B = G.createBuffer(BDesc);

    // B 生命周期横跨整图(与所有图像重叠), 用于验证缓冲/图像分堆互不影响
    G.write(T1, ERdgState::StorageBuffer);
    G.write(B, ERdgState::StorageBuffer);
    (void)G.addComputePass("UseT1B", noop);
    G.write(T2, ERdgState::StorageBuffer);
    (void)G.addComputePass("UseT2", noop);
    RenderTargetDesc RT3{T3, rhi::ELoadOp::Clear, rhi::EStoreOp::Store, std::nullopt};
    RenderTargetDesc RT4{T4, rhi::ELoadOp::Clear, rhi::EStoreOp::Store, std::nullopt};
    std::array<RenderTargetDesc, 2> Colors{RT3, RT4};
    (void)G.addRenderPass("UseT3T4", Colors, std::nullopt, noop);
    G.write(B, ERdgState::StorageBuffer);
    G.write(T5, ERdgState::StorageBuffer);
    (void)G.addComputePass("UseBT5", noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    // 生命周期: T1 只在 pass 0, T2 只在 pass 1, T3/T4 同在 pass 2, T5 在 pass 3
    PICTOR_CHECK_EQ(Plan.Resources[T1.Value].FirstPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[T1.Value].LastPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[T2.Value].FirstPass, 1u);
    PICTOR_CHECK_EQ(Plan.Resources[T2.Value].LastPass, 1u);
    PICTOR_CHECK_EQ(Plan.Resources[T3.Value].FirstPass, 2u);
    PICTOR_CHECK_EQ(Plan.Resources[T4.Value].FirstPass, 2u);

    // 不重叠 → 同一别名槽(T2 复用 T1 的区间); 重叠 → 不同槽
    PICTOR_CHECK_EQ(Plan.Resources[T1.Value].AliasOffset, 0ull);
    PICTOR_CHECK_EQ(Plan.Resources[T2.Value].AliasOffset, Plan.Resources[T1.Value].AliasOffset);
    PICTOR_CHECK_NE(Plan.Resources[T3.Value].AliasOffset, Plan.Resources[T4.Value].AliasOffset);
    // T3/T4 释放后 T5 复用回槽 0(区间分配器回收语义)
    PICTOR_CHECK_EQ(Plan.Resources[T5.Value].AliasOffset, 0ull);

    // 缓冲与图像分堆: B 独占缓冲堆且与全部图像生命周期重叠, 图像偏移不受影响
    PICTOR_CHECK_EQ(Plan.Resources[B.Value].AliasOffset, 0ull);
}

// ============================================================================
// 5. 屏障推导
// ============================================================================

PICTOR_TEST_CASE(RDG_BarrierDerivation)
{
    RDG G("barrier");
    auto T  = G.createTexture({});
    auto T2 = G.createTexture({});
    auto T3 = G.createTexture({});

    // 写(Storage)→读(ShaderReadOnly) 跨两个 pass
    G.write(T, ERdgState::StorageBuffer);
    G.write(T, ERdgState::StorageBuffer);   // 重复声明 → 去重, 不产生多余转换
    (void)G.addComputePass("WritePass", noop);
    G.read(T, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadPass", noop);

    // 连续两个 pass 都只读 → 第二个 pass 无转换
    G.read(T2, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadOnlyA", noop);
    G.read(T2, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("ReadOnlyB", noop);

    // 同 pass 内 read+write → 无中间读态, 最终为写状态
    G.read(T3, ERdgState::ShaderReadOnly);
    (void)G.addComputePass("PreReadT3", noop);
    G.read(T3, ERdgState::ShaderReadOnly);
    RenderTargetDesc RT3{T3, rhi::ELoadOp::Clear, rhi::EStoreOp::Store, std::nullopt};
    (void)G.addRenderPass("ReadWriteT3", std::span<RenderTargetDesc const>{&RT3, 1}, std::nullopt, noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    size_t const WriteIndex = static_cast<size_t>(topoIndexOf(Plan, "WritePass"));
    size_t const ReadIndex  = static_cast<size_t>(topoIndexOf(Plan, "ReadPass"));

    // 写 pass: Undefined → StorageBuffer(初始 Undefined, 首屏障)
    RdgPlan::Transition const* WTr = findTransition(Plan.Passes[WriteIndex], T);
    PICTOR_CHECK(WTr != nullptr);
    if (WTr != nullptr)
    {
        PICTOR_CHECK(WTr->Before == ERdgState::Undefined);
        PICTOR_CHECK(WTr->After == ERdgState::StorageBuffer);
    }
    // 重复声明去重: 写 pass 对 T 只有一条转换
    PICTOR_CHECK_EQ(countTransitions(Plan.Passes[WriteIndex], T), 1);

    // 读 pass: StorageBuffer → ShaderReadOnly
    RdgPlan::Transition const* RTr = findTransition(Plan.Passes[ReadIndex], T);
    PICTOR_CHECK(RTr != nullptr);
    if (RTr != nullptr)
    {
        PICTOR_CHECK(RTr->Before == ERdgState::StorageBuffer);
        PICTOR_CHECK(RTr->After == ERdgState::ShaderReadOnly);
    }

    // 连续只读: 第一个只读 pass 有 Undefined→ShaderReadOnly, 第二个无转换
    size_t const ROA = static_cast<size_t>(topoIndexOf(Plan, "ReadOnlyA"));
    size_t const ROB = static_cast<size_t>(topoIndexOf(Plan, "ReadOnlyB"));
    PICTOR_CHECK_EQ(countTransitions(Plan.Passes[ROA], T2), 1);
    PICTOR_CHECK_EQ(countTransitions(Plan.Passes[ROB], T2), 0);

    // 同 pass read+write: 恰好一条转换, 且直接进入写状态(无中间读态)
    size_t const RW = static_cast<size_t>(topoIndexOf(Plan, "ReadWriteT3"));
    PICTOR_CHECK_EQ(countTransitions(Plan.Passes[RW], T3), 1);
    RdgPlan::Transition const* RWTr = findTransition(Plan.Passes[RW], T3);
    PICTOR_CHECK(RWTr != nullptr);
    if (RWTr != nullptr)
    {
        PICTOR_CHECK(RWTr->Before == ERdgState::ShaderReadOnly);
        PICTOR_CHECK(RWTr->After == ERdgState::ColorAttachment);
    }
}

// ============================================================================
// 6. 缓存
// ============================================================================

PICTOR_TEST_CASE(RDG_CacheHit)
{
    RDG G("graph-a");
    auto T = G.createTexture({});
    G.write(T, ERdgState::StorageBuffer);
    (void)G.addComputePass("P", noop);

    RdgCache Cache;
    RdgPlan First  = G.compile(Cache);
    RdgPlan Second = G.compile(Cache);

    // 同一构图两次编译 → 缓存仅一条记录, 两次哈希一致
    PICTOR_CHECK_EQ(Cache.size(), size_t{1});
    PICTOR_CHECK_EQ(First.Hash, Second.Hash);
    PICTOR_CHECK(Cache.find(First.Hash) != nullptr);
    PICTOR_CHECK_EQ(First.Passes.size(), Second.Passes.size());

    // 相同结构、不同图名 → 哈希不同, 缓存追加一条
    RDG G2("graph-b");
    auto T2 = G2.createTexture({});
    G2.write(T2, ERdgState::StorageBuffer);
    (void)G2.addComputePass("P", noop);
    RdgPlan Other = G2.compile(Cache);

    PICTOR_CHECK_EQ(Cache.size(), size_t{2});
    PICTOR_CHECK_NE(Other.Hash, First.Hash);
}

// ============================================================================
// 7. 渲染 pass 附件
// ============================================================================

PICTOR_TEST_CASE(RDG_RenderPassAttachments)
{
    RDG G("rt");
    TextureDesc ColorDesc;
    ColorDesc.Transient = true;
    ColorDesc.Width     = 320;
    ColorDesc.Height    = 240;
    TextureDesc DepthDesc;
    DepthDesc.Format    = rhi::EFormat::D32_Float;
    DepthDesc.Usage     = rhi::EImageUsage_t::DepthStencil;
    DepthDesc.Transient = true;
    DepthDesc.Width     = 320;
    DepthDesc.Height    = 240;
    auto Color = G.createTexture(ColorDesc);
    auto Depth = G.createTexture(DepthDesc);

    // 不显式 read/write, 依赖 addRenderPass 自动附件访问
    RenderTargetDesc RT{Color, rhi::ELoadOp::Clear, rhi::EStoreOp::Store,
                        rhi::ClearColorValue{0.1f, 0.2f, 0.3f, 1.0f}};
    DepthTargetDesc DT{Depth, false, rhi::ELoadOp::Clear, rhi::EStoreOp::Store,
                       rhi::ClearDepthStencilValue{1.0f, 0}};
    (void)G.addRenderPass("RT", std::span<RenderTargetDesc const>{&RT, 1}, DT, noop);

    RdgCache Cache;
    RdgPlan Plan = G.compile(Cache);

    PICTOR_CHECK_EQ(Plan.Passes.size(), 1u);
    PICTOR_CHECK_EQ(Plan.Passes[0].Colors.size(), 1u);
    PICTOR_CHECK(Plan.Passes[0].Depth.has_value());

    // 自动写访问使资源生命周期覆盖该 pass
    PICTOR_CHECK_EQ(Plan.Resources[Color.Value].FirstPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[Color.Value].LastPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[Depth.Value].FirstPass, 0u);
    PICTOR_CHECK_EQ(Plan.Resources[Depth.Value].LastPass, 0u);

    // 自动访问生成屏障: 颜色 → ColorAttachment, 深度 → DepthWrite
    RdgPlan::Transition const* ColorTr = findTransition(Plan.Passes[0], Color);
    PICTOR_CHECK(ColorTr != nullptr);
    if (ColorTr != nullptr)
    {
        PICTOR_CHECK(ColorTr->Before == ERdgState::Undefined);
        PICTOR_CHECK(ColorTr->After == ERdgState::ColorAttachment);
    }
    RdgPlan::Transition const* DepthTr = findTransition(Plan.Passes[0], Depth);
    PICTOR_CHECK(DepthTr != nullptr);
    if (DepthTr != nullptr)
    {
        PICTOR_CHECK(DepthTr->Before == ERdgState::Undefined);
        PICTOR_CHECK(DepthTr->After == ERdgState::DepthWrite);
    }
}
