#pragma once
// ============================================================================
// RenderScene.hpp — 渲染线程场景投影(GPU 消费视图)
// ============================================================================
//
// RenderScene 只持有渲染需要的投影(网格实例/灯光/相机/大气参数…),
// apply() 消费 SceneSubmission(move), 帧间版本号可跳过未变批次。
// 后续里程碑: GPU 剔除产出(indirect 参数)、灯光聚类网格、阴影级联等
// 派生结构在此按变更意图增量重建。
//
// ==== W2/W3 增量路径(报告 §4.2; 与 v1 快照路径并存, 只增不改) ====
// v1 快照路径: apply(SceneSubmission&&) 整拷贝投影(离线/编辑器兜底),
//   meshes()/lights()/camera()/debugLines() 等访问器与 Version 语义逐字节不变。
// W2 命令流路径: 游戏线程 MeshRenderProxy → Commands(MPMCQueue) →
//   drainCommands()(帧首唯一同步点)维护槽位实例表(世代句柄)与 SoA 变换页。
// W3 剔除路径: DynamicBvh/StaticBvh + refitDynamicBvh()(仅动过的叶上浮)
//   + cull()(读 Front 变换, 产出排序 CullResult)。
//
// 帧内约定顺序(渲染线程): drainCommands() → refitDynamicBvh() → cull()
//   → …录制… → endFrame()(Prev 变换维护 + Front/Back 换向)。
//
// 槽位约定(Handle 世代语义):
//   * Instances[0] 保留无效哨兵(世代恒 0, 永不分配), 有效槽位 Index >= 1;
//   * 世代从 1 起步(0 保留无效); Destroy 世代 +1 并归还空闲链, 旧句柄即刻
//     失效; 槽位复用保留已推进的世代, 因此旧命令(世代不符)被 drain 丢弃;
//   * FreeListHead = 0 表示空闲链空(槽 0 保留, 0 可作哨兵), 链经 FreeListNext。

#include <cstdint>
#include <span>
#include <vector>

#include <infra/containers/MPMCQueue.hpp>
#include <mirfak/scene/Bvh.hpp>
#include <mirfak/scene/Culling.hpp>
#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/SceneCommand.hpp>

namespace pictor::mirfak::scene {

class RenderScene
{
public:
    RenderScene() = default;

    // ==== v1 快照路径(签名与行为完全不变) ====

    /** @brief 应用帧交换包(移动消费)。 */
    void apply(SceneSubmission&& Submission);

    [[nodiscard]] std::span<MeshComponent const> meshes() const noexcept { return Meshes; }
    [[nodiscard]] std::span<LightComponent const> lights() const noexcept { return Lights; }
    [[nodiscard]] CameraComponent const& camera() const noexcept { return Camera; }
    [[nodiscard]] std::span<ParticleSystemComponent const> particles() const noexcept { return Particles; }
    [[nodiscard]] AtmosphereComponent const& atmosphere() const noexcept { return Atmosphere; }
    [[nodiscard]] FogComponent const& fog() const noexcept { return Fog; }
    [[nodiscard]] SkyComponent const& sky() const noexcept { return Sky; }
    [[nodiscard]] std::span<DecalComponent const> decals() const noexcept { return Decals; }
    [[nodiscard]] std::span<ReflectionProbeComponent const> probes() const noexcept { return Probes; }
    [[nodiscard]] RainComponent const& rain() const noexcept { return Rain; }
    [[nodiscard]] infra::LinearColor3D const& ambient() const noexcept { return Ambient; }
    [[nodiscard]] DebugDrawList const& debugLines() const noexcept { return DebugLines; }

    [[nodiscard]] uint64_t version() const noexcept { return Version; }

    // ==== W2 命令流 ====

    /** @brief 命令队列(游戏线程唯一入口: 代理注入/测试组包)。 */
    [[nodiscard]] infra::MPMCQueue<SceneCommand>& commands() noexcept { return Commands; }

    /**
     * @brief 帧首唯一同步点: 消费全部命令并应用到槽位表/BVH/变换页。
     * @note 单所有者(渲染线程); 批式 tryPopBulk 排空队列。
     */
    void drainCommands();

    // ==== W3 BVH 与剔除 ====

    /** @brief 仅对"动过的"动态叶 refit 上浮; 静态树脏(结构变更)时整树重建。 */
    void refitDynamicBvh();

    /**
     * @brief 视锥剔除: 遍历两棵 BVH 读 Front 变换, 过滤 Visible/Mask,
     *        按 (RenderGroup, Mesh, Material) 排序输出。
     * @param Camera 相机
     * @param Aspect 帧视图宽高比(W/H, 由帧视图传入; 视锥经 viewProj(Aspect)
     *               提取, 签名不带默认值以强制调用方显式指定 —— 评审修复 H5,
     *               原实现固定 1.0 会错误剔除宽视口的屏幕边缘实例)
     * @note 前置: drainCommands + refitDynamicBvh 已完成。
     */
    [[nodiscard]] CullResult cull(CameraComponent const& Camera, float Aspect) const;

    /**
     * @brief 读取 Front 页变换(剔除/录制读侧唯一入口)。
     * @param Page TransformPage 索引; Slot 页内槽位(0..PageSize-1)
     */
    [[nodiscard]] infra::Mat4f const& frontTransform(uint32_t Page, uint32_t Slot) const noexcept;

    /**
     * @brief 帧尾: 维护 PrevLocalToWorld(运动向量)并交换 Front/Back 换向。
     * @note 本帧收到变换命令的槽位跳过 Prev 拷贝(命令已写入正确 Prev)。
     */
    void endFrame();

    // ==== 查询(测试/调试) ====

    /** @brief 槽位实例表(含 [0] 无效哨兵; 只读)。 */
    [[nodiscard]] std::span<RSceneInstance const> instances() const noexcept { return Instances; }

    /** @brief 按槽位取实例; 越界返回 nullptr。 */
    [[nodiscard]] RSceneInstance const* tryGetInstance(uint32_t Slot) const noexcept
    {
        return Slot < Instances.size() ? &Instances[Slot] : nullptr;
    }

    /** @brief 句柄有效性: 索引在界 && 世代匹配 && 槽位存活。
     *  @note 与 isTargetAlive 同语义(仅入参形式不同: 句柄 vs 拆开的
     *        Index/Epoch), 委托后者以保持单一语义来源(评审修复 L14)。 */
    [[nodiscard]] bool isRefAlive(SceneInstanceRef Ref) const noexcept
    {
        return isTargetAlive(Ref.Index, Ref.Epoch);
    }

    /** @brief 命令流帧号(drainCommands 递增; CullResult::FrameNumber 来源)。 */
    [[nodiscard]] uint64_t cullFrameNumber() const noexcept { return CullFrameNumber; }

private:
    // ---- v1 快照成员(不变) ----
    std::vector<MeshComponent> Meshes;
    std::vector<LightComponent> Lights;
    CameraComponent Camera;
    std::vector<ParticleSystemComponent> Particles;
    AtmosphereComponent Atmosphere;
    FogComponent Fog;
    SkyComponent Sky;
    std::vector<DecalComponent> Decals;
    std::vector<ReflectionProbeComponent> Probes;
    RainComponent Rain;
    infra::LinearColor3D Ambient{0.15f, 0.15f, 0.18f};
    DebugDrawList DebugLines;
    uint64_t Version{0};

    // ---- W2 槽位实例表 ----
    std::vector<RSceneInstance> Instances;   // [0] 保留无效哨兵(世代 0, 永不分配)
    std::vector<uint32_t> FreeListNext;      // 与 Instances 平行的空闲链后继
    uint32_t FreeListHead{0};                // 0 = 空闲链空(槽 0 保留故 0 可作哨兵)

    // ---- W2 变换 SoA 双缓冲页 ----
    std::vector<TransformPage> TransformPages;
    std::vector<uint32_t> FreeTransformSlots; // 空闲 (Page<<8 | Slot) 栈
    uint32_t TransformWatermark{0};           // 追加分配水位(Page = wm>>8, Slot = wm&0xFF)
    uint8_t TransformFrontIndex{0};           // Front 页索引(0/1), 帧尾取反换向

    // ---- W3 BVH 与剔除维护 ----
    Bvh DynamicBvh;                           // 动态实例: 每帧 refit 上浮
    Bvh StaticBvh;                            // 静态实例: 建一次, 结构变更整树重建
    bool StaticBvhDirty{false};
    std::vector<uint32_t> DirtyLeaves;        // 本帧动过的动态叶(重复无害, refit 幂等)
    std::vector<uint32_t> TouchedSlotsThisFrame; // 本帧收到变换命令的槽位(endFrame 跳过 Prev 拷贝)

    // ---- W2 命令队列 ----
    infra::MPMCQueue<SceneCommand> Commands;  // 游戏线程 push, drainCommands 消费
    uint64_t CullFrameNumber{0};

    // ---- W3 剔除 scratch(渲染线程独占; cull 为 const 成员故用 mutable) ----
    mutable std::vector<uint32_t> CullStackScratch; // 显式栈遍历的复用缓冲(评审修复 L8: 免每帧堆分配)

    // ---- 内部 ----
    void applyCommand(SceneCommand const& Command);
    [[nodiscard]] bool isTargetAlive(uint32_t Slot, uint32_t Epoch) const noexcept;
    [[nodiscard]] uint32_t allocSlot();
    void freeSlot(uint32_t Slot) noexcept;
    void allocTransformSlot(uint32_t& OutPage, uint32_t& OutSlot);
    void freeTransformSlot(uint32_t Page, uint32_t Slot) noexcept;
    void writeTransformBothPages(uint32_t Page, uint32_t Slot, infra::Mat4f const& Matrix) noexcept;
    void applyUpdateTransform(uint32_t Slot, infra::Mat4f const& NewLocalToWorld);
    [[nodiscard]] infra::AABB worldBounds(RSceneInstance const& Instance) const noexcept;
    void rebuildStaticBvh();
};

} // namespace pictor::mirfak::scene
