// ============================================================================
// RenderScene.cpp — 渲染线程场景投影(GPU 消费视图)
// ============================================================================
//
// apply() 消费 SceneSubmission(move 语义): 容器逐字段 move, 平凡类型
// (相机/大气/雾/天空)直接拷贝; Version 取自 Submission, 帧间可用版本号
// 跳过未变批次。
//
// ==== W2/W3 增量路径 ====
// drainCommands() 帧首排空命令队列: Create 分配槽位(世代句柄)并回填握手
// 单元格; Destroy 世代 +1 归还空闲链; 所有实例定向命令经 (槽位, 世代)
// 校验, 不符即丢弃(槽位复用后旧命令自然失效); Static 实例收到
// UpdateTransform 属协议违例(跨信任边界, 所有构建配置统一走降频日志并
// 丢弃, 不以 assert 终止进程 —— 评审修复 M4)。
// 变换写入 SoA 双缓冲页(两页同写 → 当帧立即可见 + 换向后不丢), 叶包围盒
// 就地更新并登记脏叶; refitDynamicBvh() 仅对脏叶上浮 refit。
// cull() 遍历两棵 BVH 读 Front 变换, 过滤 Visible/Mask, 按
// (RenderGroup, Mesh, Material) 排序产出 CullResult。

#include <mirfak/scene/RenderScene.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <utility>

namespace pictor::mirfak::scene {

namespace {
    // Static 实例收 UpdateTransform 的协议违例计数(日志降频, 评审修复)。
    std::atomic<uint64_t> StaticTransformViolationCount{0};
} // namespace

// ============================================================================
// v1 快照路径(行为不变)
// ============================================================================

void RenderScene::apply(SceneSubmission&& Submission)
{
    Meshes = std::move(Submission.Meshes);
    Lights = std::move(Submission.Lights);
    Camera = Submission.Camera; // 平凡类型, move 即拷贝
    Particles = std::move(Submission.Particles);
    Atmosphere = Submission.Atmosphere;
    Fog = Submission.Fog;
    Sky = Submission.Sky;
    Decals = std::move(Submission.Decals);
    Probes = std::move(Submission.Probes);
    Rain = Submission.Rain;
    Ambient = Submission.Ambient;
    DebugLines = std::move(Submission.DebugLines);
    Version = Submission.Version;
}

// ============================================================================
// W2 命令流: 槽位分配与世代
// ============================================================================

uint32_t RenderScene::allocSlot()
{
    uint32_t Slot;
    if (FreeListHead != 0) {
        Slot = FreeListHead;
        FreeListHead = FreeListNext[Slot];
        FreeListNext[Slot] = 0;
    }
    else {
        Slot = static_cast<uint32_t>(Instances.size());
        Instances.emplace_back();
        FreeListNext.push_back(0);
        if (Slot == 0) {
            // 槽 0 保留无效哨兵(世代恒 0, 永不分配), 真实首槽从 1 起步。
            Instances.emplace_back();
            FreeListNext.push_back(0);
            Slot = 1;
        }
    }

    RSceneInstance& Instance = Instances[Slot];
    if (Instance.Epoch == 0) {
        Instance.Epoch = 1; // 新槽首次使用: 世代 1 起步(0 保留无效)
    }
    // 复用槽: 保留 Destroy 已推进的世代 —— 旧句柄/旧命令失效的依据。
    Instance.Flags = EInstanceFlags::None;
    Instance.Kind = EInstanceKind::StaticMesh;
    Instance.VisibilityMask = 0xFF;
    Instance.RenderGroup = 0;
    Instance.LodCount = 1;
    Instance.Mesh = MeshHandle{};
    Instance.Materials.fill(MaterialHandle{});
    Instance.MaterialCount = 0;
    Instance.LocalBounds = infra::AABB{};
    Instance.TransformPage = 0;
    Instance.TransformSlot = 0;
    Instance.BvhLeaf = Bvh::InvalidNode;
    return Slot;
}

void RenderScene::freeSlot(uint32_t Slot) noexcept
{
    Instances[Slot].Epoch += 1; // 旧句柄即刻失效
    if (Instances[Slot].Epoch == 0) {
        Instances[Slot].Epoch = 1; // 理论回绕防御(单槽复用 2^32 次, 实际不可达)
    }
    Instances[Slot].BvhLeaf = Bvh::InvalidNode;
    FreeListNext[Slot] = FreeListHead;
    FreeListHead = Slot;
}

bool RenderScene::isTargetAlive(uint32_t Slot, uint32_t Epoch) const noexcept
{
    return Slot >= 1 && Slot < Instances.size()
        && Instances[Slot].Epoch != 0
        && Instances[Slot].Epoch == Epoch
        && Instances[Slot].BvhLeaf != Bvh::InvalidNode;
}

// ============================================================================
// W2 变换 SoA 双缓冲页
// ============================================================================

void RenderScene::allocTransformSlot(uint32_t& OutPage, uint32_t& OutSlot)
{
    if (!FreeTransformSlots.empty()) {
        uint32_t const Packed = FreeTransformSlots.back();
        FreeTransformSlots.pop_back();
        OutPage = Packed >> 8;
        OutSlot = Packed & 0xFF;
        return;
    }
    uint32_t const Watermark = TransformWatermark++;
    OutPage = Watermark >> 8;
    OutSlot = Watermark & 0xFF;
    if (OutPage == TransformPages.size()) {
        TransformPages.emplace_back();
    }
}

void RenderScene::freeTransformSlot(uint32_t Page, uint32_t Slot) noexcept
{
    FreeTransformSlots.push_back((Page << 8) | Slot);
}

void RenderScene::writeTransformBothPages(uint32_t Page, uint32_t Slot, infra::Mat4f const& Matrix) noexcept
{
    TransformPages[Page].LocalToWorld[0][Slot] = Matrix;
    TransformPages[Page].LocalToWorld[1][Slot] = Matrix;
}

infra::Mat4f const& RenderScene::frontTransform(uint32_t Page, uint32_t Slot) const noexcept
{
    assert(Page < TransformPages.size() && Slot < TransformPage::PageSize);
    return TransformPages[Page].LocalToWorld[TransformFrontIndex][Slot];
}

void RenderScene::applyUpdateTransform(uint32_t Slot, infra::Mat4f const& NewLocalToWorld)
{
    RSceneInstance& Instance = Instances[Slot];
    uint32_t const Page = Instance.TransformPage;
    uint32_t const SlotInPage = Instance.TransformSlot;
    uint32_t const Front = TransformFrontIndex;
    uint32_t const Back = Front ^ 1;

    // 运动向量: 上一可见变换进 Prev(两页同写, 帧尾换向不丢), 再落新变换。
    infra::Mat4f const Old = TransformPages[Page].LocalToWorld[Front][SlotInPage];
    TransformPages[Page].PrevLocalToWorld[Front][SlotInPage] = Old;
    TransformPages[Page].PrevLocalToWorld[Back][SlotInPage] = Old;
    TransformPages[Page].LocalToWorld[Front][SlotInPage] = NewLocalToWorld;
    TransformPages[Page].LocalToWorld[Back][SlotInPage] = NewLocalToWorld;
    TouchedSlotsThisFrame.push_back(Slot); // endFrame 跳过本槽的 Prev 覆盖

    // BVH 叶: 新世界盒就地写入, 登记脏叶(上浮 refit 由 refitDynamicBvh 批量做)。
    infra::AABB const World = Instance.LocalBounds.transformed(NewLocalToWorld);
    DynamicBvh.updateLeafBounds(Instance.BvhLeaf, World);
    DirtyLeaves.push_back(Instance.BvhLeaf);
}

// ============================================================================
// W2 命令消费(帧首唯一同步点)
// ============================================================================

void RenderScene::drainCommands()
{
    std::array<SceneCommand, 256> Batch;
    size_t Count = Commands.tryPopBulk(Batch.begin(), Batch.size());
    while (Count > 0) {
        for (size_t Index = 0; Index < Count; ++Index) {
            applyCommand(Batch[Index]);
        }
        Count = Commands.tryPopBulk(Batch.begin(), Batch.size());
    }
    ++CullFrameNumber; // 每帧一次(即便无命令): 帧号单调
}

void RenderScene::applyCommand(SceneCommand const& Command)
{
    switch (Command.Op) {
        case SceneCommand::EOp::Create: {
            CreatePayload const Payload = Command.as<CreatePayload>();
            uint32_t const Slot = allocSlot();
            RSceneInstance& Instance = Instances[Slot];
            Instance.Flags = Payload.Flags;
            Instance.Kind = Payload.Kind;
            Instance.VisibilityMask = Payload.VisibilityMask;
            Instance.RenderGroup = Payload.RenderGroup;
            Instance.Mesh = Payload.Mesh;
            Instance.MaterialCount = Payload.MaterialCount; // 材质经 SetAssets 补齐

            allocTransformSlot(Instance.TransformPage, Instance.TransformSlot);
            writeTransformBothPages(Instance.TransformPage, Instance.TransformSlot, Payload.LocalToWorld);
            TransformPages[Instance.TransformPage].PrevLocalToWorld[0][Instance.TransformSlot] = Payload.LocalToWorld;
            TransformPages[Instance.TransformPage].PrevLocalToWorld[1][Instance.TransformSlot] = Payload.LocalToWorld;

            bool const Static = hasFlag(Payload.Flags, EInstanceFlags::Static);
            Bvh& Tree = Static ? StaticBvh : DynamicBvh;
            // 初始叶盒: 本地包围盒随 UpdateBounds 补齐(96B 载荷预算内二者拆分),
            // 此刻先用变换原点处的点盒占位(剔除保守性: 点盒只会漏不会多)。
            infra::Vec3f const Origin = Payload.LocalToWorld.transformPoint(infra::Vec3f{});
            Instance.BvhLeaf = Tree.insertLeaf(infra::AABB{Origin, Origin}, Slot);
            if (Static) {
                StaticBvhDirty = true; // 静态树结构变更: 下一帧 refit 前整树重建
            }

            // 握手回填(经代理的原子单元格, 一次 store)。
            if (Payload.RefOut != nullptr) {
                Payload.RefOut->store(SceneInstanceRef{Slot, Instance.Epoch}, std::memory_order_release);
            }
            break;
        }

        case SceneCommand::EOp::Destroy: {
            DestroyPayload const Payload = Command.as<DestroyPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令(世代不符/槽位已失效): 丢弃
            }
            RSceneInstance& Instance = Instances[Command.Slot];
            bool const Static = hasFlag(Instance.Flags, EInstanceFlags::Static);
            (Static ? StaticBvh : DynamicBvh).removeLeaf(Instance.BvhLeaf);
            if (Static) {
                StaticBvhDirty = true;
            }
            freeTransformSlot(Instance.TransformPage, Instance.TransformSlot);
            freeSlot(Command.Slot);
            break;
        }

        case SceneCommand::EOp::UpdateTransform: {
            UpdateTransformPayload const Payload = Command.as<UpdateTransformPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令丢弃
            }
            if (hasFlag(Instances[Command.Slot].Flags, EInstanceFlags::Static)) {
                // 协议违例: 静态实例不允许收变换命令(报告 §4.2)。跨信任边界
                // (游戏线程 → 渲染线程)的协议违例不得以 assert 终止进程 ——
                // 评审修复(M4): 删除 Debug 硬断言, 所有构建配置统一走降频
                // 日志路径(前 3 次逐条, 之后每 1000 次一条)并丢弃命令
                // (Epoch 校验与丢弃语义保持不变)。
                uint64_t const Count =
                    StaticTransformViolationCount.fetch_add(1, std::memory_order_relaxed);
                if (Count < 3 || Count % 1000 == 0) {
                    std::fprintf(stderr,
                                 "[RenderScene] Static 实例(slot=%u)收到 UpdateTransform, "
                                 "已丢弃(累计 %llu 次)\n",
                                 Command.Slot, static_cast<unsigned long long>(Count + 1));
                }
                break;
            }
            applyUpdateTransform(Command.Slot, Payload.LocalToWorld);
            break;
        }

        case SceneCommand::EOp::UpdateBounds: {
            UpdateBoundsPayload const Payload = Command.as<UpdateBoundsPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令丢弃
            }
            RSceneInstance& Instance = Instances[Command.Slot];
            Instance.LocalBounds = Payload.LocalBounds;
            if (hasFlag(Instance.Flags, EInstanceFlags::Static)) {
                StaticBvhDirty = true; // 静态叶盒变化 → 整树重建(不参与逐帧 refit)
            }
            else {
                infra::AABB const World = Payload.LocalBounds.transformed(
                    frontTransform(Instance.TransformPage, Instance.TransformSlot));
                DynamicBvh.updateLeafBounds(Instance.BvhLeaf, World);
                DirtyLeaves.push_back(Instance.BvhLeaf);
            }
            break;
        }

        case SceneCommand::EOp::SetVisibility: {
            SetVisibilityPayload const Payload = Command.as<SetVisibilityPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令丢弃
            }
            RSceneInstance& Instance = Instances[Command.Slot];
            // 相机掩码(评审修复 M3: 载荷已统一为 uint8_t, 不再 &0xFF 截断;
            // M2 帧视图掩码求交落地前仅支持全 0 = 不可见语义, 由 cull 过滤)。
            Instance.VisibilityMask = Payload.VisibilityMask;
            if (Payload.Visible != 0) {
                Instance.Flags |= EInstanceFlags::Visible;
            }
            else {
                Instance.Flags &= ~EInstanceFlags::Visible;
            }
            break;
        }

        case SceneCommand::EOp::SetAssets: {
            SetAssetsPayload const Payload = Command.as<SetAssetsPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令丢弃
            }
            RSceneInstance& Instance = Instances[Command.Slot];
            Instance.Mesh = Payload.Mesh;
            Instance.MaterialCount = Payload.MaterialCount;
            Instance.Materials = Payload.Materials;
            // 包围盒随网格变化: 调用方随后发 UpdateBounds(载荷预算内二者拆分)。
            break;
        }

        case SceneCommand::EOp::UpdateParticles: {
            UpdateParticlesPayload const Payload = Command.as<UpdateParticlesPayload>();
            if (!isTargetAlive(Command.Slot, Payload.Epoch)) {
                break; // 旧命令丢弃
            }
            // M4 GPU 粒子落地前的占位: 世代校验通过即消费, 参数暂存语义留白
            // (模拟参数届时写入粒子 SSBO 头, 不参与本里程碑剔除)。
            (void)Payload;
            break;
        }
    }
}

// ============================================================================
// W3 BVH 维护与剔除
// ============================================================================

infra::AABB RenderScene::worldBounds(RSceneInstance const& Instance) const noexcept
{
    return Instance.LocalBounds.transformed(frontTransform(Instance.TransformPage, Instance.TransformSlot));
}

void RenderScene::rebuildStaticBvh()
{
    StaticBvh.clear();
    for (uint32_t Slot = 1; Slot < Instances.size(); ++Slot) {
        RSceneInstance& Instance = Instances[Slot];
        if (Instance.BvhLeaf == Bvh::InvalidNode) {
            continue; // 空闲槽
        }
        if (!hasFlag(Instance.Flags, EInstanceFlags::Static)) {
            continue;
        }
        Instance.BvhLeaf = StaticBvh.insertLeaf(worldBounds(Instance), Slot);
    }
    StaticBvhDirty = false;
}

void RenderScene::refitDynamicBvh()
{
    if (StaticBvhDirty) {
        rebuildStaticBvh(); // 静态树: 结构/包围盒变更整树重建(不参与逐帧 refit)
    }
    for (uint32_t Leaf : DirtyLeaves) {
        DynamicBvh.refitFrom(Leaf); // 仅动过的叶上浮; 陈旧索引由 Bvh 内部防御
    }
    DirtyLeaves.clear();
}

CullResult RenderScene::cull(CameraComponent const& CameraIn, float Aspect) const
{
    CullResult Result;
    Result.FrameNumber = CullFrameNumber;
    // 评审修复(L8): 结果向量按实例数上限预留, 免逐实例重分配。
    Result.VisibleSlots.reserve(Instances.size());
    Result.VisibleLights.reserve(Instances.size() / 4 + 4);

    // 视锥提取: 宽高比由帧视图传入(评审修复 H5: 签名强制调用方显式指定,
    // 原固定 1.0 会错误剔除宽视口的屏幕边缘实例)。
    infra::Frustum const Frustum = infra::Frustum::extractFromMatrix(CameraIn.viewProj(Aspect));

    // 显式栈遍历(避免深层递归); 内部节点盒全出 → 整枝剪掉, 叶盒精确判定。
    // 评审修复(L8): 栈复用成员 scratch(渲染线程独占, 无需每帧堆分配)。
    std::vector<uint32_t>& Stack = CullStackScratch;
    auto Collect = [&](Bvh const& Tree) {
        if (Tree.empty()) {
            return;
        }
        Stack.clear();
        Stack.reserve(64);
        Stack.push_back(Tree.root());
        while (!Stack.empty()) {
            uint32_t const NodeIndex = Stack.back();
            Stack.pop_back();
            BvhNode const& Node = Tree.node(NodeIndex);
            if (!Frustum.intersects(Node.Bounds)) {
                continue;
            }
            if (Tree.isLeaf(NodeIndex)) {
                uint32_t const Slot = Node.Leaf.FirstLeaf;
                if (Slot >= Instances.size()) {
                    continue; // 防御(理论不可达: 叶随实例同生共死)
                }
                RSceneInstance const& Instance = Instances[Slot];
                if (!hasFlag(Instance.Flags, EInstanceFlags::Visible)) {
                    continue;
                }
                if (Instance.VisibilityMask == 0) {
                    continue;
                }
                if (Instance.Kind == EInstanceKind::Light) {
                    Result.VisibleLights.push_back(Slot);
                }
                else {
                    Result.VisibleSlots.push_back(Slot);
                }
            }
            else {
                Stack.push_back(Node.Internal.Right);
                Stack.push_back(Node.Internal.Left);
            }
        }
    };
    Collect(DynamicBvh);
    Collect(StaticBvh);

    // 排序键: (RenderGroup, Mesh, Material[0], 槽位) —— 报告 §4.2, 槽位作稳定决胜。
    auto const Less = [&](uint32_t Left, uint32_t Right) {
        RSceneInstance const& A = Instances[Left];
        RSceneInstance const& B = Instances[Right];
        if (A.RenderGroup != B.RenderGroup) {
            return A.RenderGroup < B.RenderGroup;
        }
        if (A.Mesh < B.Mesh) {
            return true;
        }
        if (B.Mesh < A.Mesh) {
            return false;
        }
        MaterialHandle const MaterialA = A.MaterialCount > 0 ? A.Materials[0] : MaterialHandle{};
        MaterialHandle const MaterialB = B.MaterialCount > 0 ? B.Materials[0] : MaterialHandle{};
        if (MaterialA < MaterialB) {
            return true;
        }
        if (MaterialB < MaterialA) {
            return false;
        }
        return Left < Right;
    };
    std::sort(Result.VisibleSlots.begin(), Result.VisibleSlots.end(), Less);
    return Result;
}

// ============================================================================
// 帧尾: Prev 变换维护 + Front/Back 换向
// ============================================================================

void RenderScene::endFrame()
{
    uint32_t const Front = TransformFrontIndex;
    uint32_t const Back = Front ^ 1;

    // 评审修复: 原实现每槽位 std::find(TouchedSlotsThisFrame) → O(n×m),
    // 大量实例时帧尾成为热点; 排序后二分查找 → O((n+m)log m)。
    std::sort(TouchedSlotsThisFrame.begin(), TouchedSlotsThisFrame.end());
    for (uint32_t Slot = 1; Slot < Instances.size(); ++Slot) {
        RSceneInstance const& Instance = Instances[Slot];
        if (Instance.BvhLeaf == Bvh::InvalidNode) {
            continue; // 空闲槽
        }
        // 本帧收到变换命令的槽位: Prev 已由命令写入, 跳过覆盖。
        bool const Touched = std::binary_search(TouchedSlotsThisFrame.begin(),
                                                TouchedSlotsThisFrame.end(), Slot);
        if (Touched) {
            continue;
        }
        TransformPages[Instance.TransformPage].PrevLocalToWorld[Back][Instance.TransformSlot]
            = TransformPages[Instance.TransformPage].LocalToWorld[Front][Instance.TransformSlot];
    }
    TouchedSlotsThisFrame.clear();
    TransformFrontIndex = static_cast<uint8_t>(Back);
}

} // namespace pictor::mirfak::scene
