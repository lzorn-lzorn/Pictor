// ============================================================================
// BvhTests.cpp — W3 BVH 单测(纯 CPU)
// ============================================================================
//
// 覆盖(任务书 W3 完成标准):
//   随机 AABB 插入/refit 后父盒 ⊇ 子盒(并集精确相等);
//   随机移除后不变量保持 + 自根可达的存活叶集合正确;
//   10k 随机盒 vs 暴力视锥遍历, 剔除结果集合相等;
//   空场景 / 全可见 / 全不可见边界。

#include "TestHarness.hpp"
#include "SceneTestHelpers.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include <infra/math/Geometry.hpp>
#include <mirfak/scene/Bvh.hpp>
#include <mirfak/scene/MeshRenderProxy.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/scene/Scene.hpp>

using namespace pictor::mirfak::scene;

// ----------------------------------------------------------------------------

namespace {

infra::AABB randomBox(std::mt19937& Rng, float Range, float HalfMin, float HalfMax)
{
    std::uniform_real_distribution<float> Position(-Range, Range);
    std::uniform_real_distribution<float> Half(HalfMin, HalfMax);
    infra::Vec3f const Center{Position(Rng), Position(Rng), Position(Rng)};
    infra::Vec3f const HalfVec{Half(Rng), Half(Rng), Half(Rng)};
    return infra::AABB{Center - HalfVec, Center + HalfVec};
}

/** @brief 不变量: 每个内部节点盒 == 其两孩子盒的并集(逐位精确)。 */
void checkParentUnionInvariant(Bvh const& Tree)
{
    for (uint32_t Index = 0; Index < Tree.nodes().size(); ++Index) {
        if (Tree.isLeaf(Index)) {
            continue;
        }
        BvhNode const& Node = Tree.node(Index);
        infra::AABB const United = Tree.node(Node.Internal.Left).Bounds
                                       .united(Tree.node(Node.Internal.Right).Bounds);
        CHECK(United == Node.Bounds);
    }
}

/** @brief 自根遍历收集存活叶的槽位集合。 */
std::vector<uint32_t> collectReachableSlots(Bvh const& Tree)
{
    std::vector<uint32_t> Slots;
    if (Tree.empty()) {
        return Slots;
    }
    std::vector<uint32_t> Stack;
    Stack.push_back(Tree.root());
    while (!Stack.empty()) {
        uint32_t const NodeIndex = Stack.back();
        Stack.pop_back();
        BvhNode const& Node = Tree.node(NodeIndex);
        if (Tree.isLeaf(NodeIndex)) {
            Slots.push_back(Node.Leaf.FirstLeaf);
        }
        else {
            Stack.push_back(Node.Internal.Right);
            Stack.push_back(Node.Internal.Left);
        }
    }
    return Slots;
}

} // namespace

// ----------------------------------------------------------------------------

TEST_CASE(BvhInsertRefitParentContainsChildren)
{
    Bvh Tree;
    std::mt19937 Rng(12345);
    for (int32_t Index = 0; Index < 2000; ++Index) {
        Tree.insertLeaf(randomBox(Rng, 50.0f, 0.1f, 3.0f), static_cast<uint32_t>(Index));
    }
    checkParentUnionInvariant(Tree); // 增量插入后不变量即成立
    Tree.refitAll();
    checkParentUnionInvariant(Tree); // 全量 refit 后仍成立(幂等)
    CHECK(!Tree.empty());
}

TEST_CASE(BvhRemoveKeepsInvariantAndReachability)
{
    Bvh Tree;
    std::mt19937 Rng(7);
    std::vector<std::optional<uint32_t>> LeafForSlot;

    auto Insert = [&](uint32_t Slot) {
        uint32_t const Leaf = Tree.insertLeaf(randomBox(Rng, 20.0f, 0.1f, 1.0f), Slot);
        LeafForSlot.resize((std::max)(LeafForSlot.size(), static_cast<size_t>(Slot) + 1));
        LeafForSlot[Slot] = Leaf;
    };

    for (uint32_t Slot = 0; Slot < 800; ++Slot) {
        Insert(Slot);
    }

    // 随机移除 300 个。
    uint32_t Removed = 0;
    for (uint32_t Slot = 0; Slot < 800 && Removed < 300; ++Slot) {
        if (Slot % 2 == 0 && LeafForSlot[Slot].has_value() && (Rng() % 3) != 0) {
            Tree.removeLeaf(*LeafForSlot[Slot]);
            LeafForSlot[Slot].reset();
            ++Removed;
        }
    }
    for (uint32_t Slot = 800; Slot < 1200; ++Slot) {
        Insert(Slot);
    }

    checkParentUnionInvariant(Tree);

    // 可达性: 自根遍历的存活叶集合与记录一致。
    std::vector<uint32_t> const Reachable = collectReachableSlots(Tree);
    std::vector<uint32_t> Expected;
    for (uint32_t Slot = 0; Slot < LeafForSlot.size(); ++Slot) {
        if (LeafForSlot[Slot].has_value()) {
            Expected.push_back(Slot);
        }
    }
    std::vector<uint32_t> ReachableSorted = Reachable;
    std::sort(ReachableSorted.begin(), ReachableSorted.end());
    std::sort(Expected.begin(), Expected.end());
    CHECK(ReachableSorted == Expected);
}

TEST_CASE(CullMatchesBruteForce10k)
{
    RenderScene Scene;
    std::mt19937 Rng(2024);

    struct BoxData
    {
        infra::AABB Bounds;
        infra::Mat4f LocalToWorld;
    };
    std::vector<BoxData> Boxes(10000);
    for (size_t Index = 0; Index < Boxes.size(); ++Index) {
        infra::Vec3f const Center = infra::Vec3f{
            std::uniform_real_distribution<float>(-60.0f, 60.0f)(Rng),
            std::uniform_real_distribution<float>(-60.0f, 60.0f)(Rng),
            std::uniform_real_distribution<float>(-60.0f, 60.0f)(Rng),
        };
        Boxes[Index].Bounds = scenetest::makeBox(Center,
            std::uniform_real_distribution<float>(0.1f, 2.0f)(Rng));
        Boxes[Index].LocalToWorld = scenetest::makeTransform(Center).toMatrix();
    }

    // 命令直发(槽位 1..N, 世代 1); 队列满即 drain(同生产者 FIFO 保序)。
    for (size_t Index = 0; Index < Boxes.size(); ++Index) {
        CreatePayload Payload;
        Payload.Flags = EInstanceFlags::Visible;
        Payload.Kind = EInstanceKind::StaticMesh;
        Payload.Mesh = scenetest::makeMesh();
        Payload.LocalToWorld = Boxes[Index].LocalToWorld;
        SceneCommand Command = SceneCommand::make(SceneCommand::EOp::Create, 0, Payload);
        while (!Scene.commands().tryPush(Command)) {
            Scene.drainCommands();
        }
    }
    for (size_t Index = 0; Index < Boxes.size(); ++Index) {
        UpdateBoundsPayload Payload;
        Payload.Epoch = 1; // 全新槽位世代 1
        Payload.LocalBounds = Boxes[Index].Bounds;
        SceneCommand Command = SceneCommand::make(
            SceneCommand::EOp::UpdateBounds, static_cast<uint32_t>(Index + 1), Payload);
        while (!Scene.commands().tryPush(Command)) {
            Scene.drainCommands();
        }
    }
    Scene.drainCommands();
    Scene.refitDynamicBvh();

    CameraComponent Camera;
    Camera.Position = infra::Vec3f{0.0f, 20.0f, 40.0f};
    Camera.LookAt = infra::Vec3f{0.0f, 0.0f, 0.0f};

    // 暴力参照: 与 cull 同一视锥提取与同一叶盒(逐位一致)。
    infra::Frustum const Frustum = infra::Frustum::extractFromMatrix(Camera.viewProj(1.0f));
    std::vector<uint32_t> Expected;
    for (size_t Index = 0; Index < Boxes.size(); ++Index) {
        if (Frustum.intersects(Boxes[Index].Bounds.transformed(Boxes[Index].LocalToWorld))) {
            Expected.push_back(static_cast<uint32_t>(Index + 1));
        }
    }
    std::sort(Expected.begin(), Expected.end());

    CullResult const Result = Scene.cull(Camera, 1.0f);
    std::vector<uint32_t> Got = Result.VisibleSlots;
    std::sort(Got.begin(), Got.end());

    CHECK(Got == Expected);
    CHECK(Result.VisibleLights.empty());
    CHECK(!Expected.empty()); // 抽样场景应既有可见也有不可见
    CHECK(Expected.size() < Boxes.size());
}

TEST_CASE(CullBoundaryEmptyAllVisibleAllInvisible)
{
    CameraComponent Camera; // 默认: 位于 (0,1.5,5) 望向 (0,0.5,0), FOV 60°

    // 空场景。
    {
        RenderScene Scene;
        CullResult const Result = Scene.cull(Camera, 1.0f);
        CHECK(Result.VisibleSlots.empty());
        CHECK(Result.VisibleLights.empty());
    }

    // 全不可见(无 Visible 标志): 即便盒在视锥内也不产出。
    {
        RenderScene Scene;
        std::vector<std::unique_ptr<MeshRenderProxy>> Proxies; // 代理不可移动: 堆持
        for (int32_t Index = 0; Index < 5; ++Index) {
            Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
            scenetest::addInstance(Scene, *Proxies.back(), EInstanceKind::StaticMesh,
                                   EInstanceFlags::None, scenetest::makeMesh(),
                                   scenetest::makeBox({0.0f, 0.0f, -5.0f - Index}, 0.5f),
                                   scenetest::makeTransform({0.0f, 0.0f, -5.0f - Index}));
        }
        CullResult const Result = Scene.cull(Camera, 1.0f);
        CHECK(Result.VisibleSlots.empty());
    }

    // 全可见: 盒全在视锥内。
    {
        RenderScene Scene;
        std::vector<std::unique_ptr<MeshRenderProxy>> Proxies; // 代理不可移动: 堆持
        for (int32_t Index = 0; Index < 5; ++Index) {
            Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
            scenetest::addBox(Scene, *Proxies.back(),
                              {0.0f, 0.0f, -5.0f - static_cast<float>(Index)}, 0.5f);
        }
        CullResult const Result = Scene.cull(Camera, 1.0f);
        CHECK_EQ(Result.VisibleSlots.size(), 5u);
    }
}
