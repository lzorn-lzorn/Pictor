// ============================================================================
// SceneCommandTests.cpp — W2 命令流/槽位表/代理单测(纯 CPU)
// ============================================================================
//
// 覆盖(任务书 W2 完成标准):
//   布局断言(SceneCommand 128B / 载荷尺寸 / 平凡可拷贝);
//   创建 → 句柄有效(握手回填); 销毁 → 旧句柄失效(Epoch);
//   槽位复用 → 旧命令丢弃; 载荷 as<T>()/store<T>() 往返;
//   队列满 tryPush 失败语义; 代理"仅实际变化入队"; 可见性应用; 帧尾换向。

#include "TestHarness.hpp"
#include "SceneTestHelpers.hpp"

#include <cstdint>
#include <optional>
#include <thread>

#include <infra/containers/MPMCQueue.hpp>
#include <infra/math/Matrix.hpp>
#include <mirfak/scene/MeshRenderProxy.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/scene/SceneCommand.hpp>

using namespace pictor::mirfak::scene;

// ----------------------------------------------------------------------------

TEST_CASE(SceneCommandLayoutAndPayloadRoundtrip)
{
    // 布局契约(与头内 static_assert 一致, 测试侧再记录一次)。
    static_assert(sizeof(SceneCommand) == 128);
    static_assert(alignof(SceneCommand) == 128);
    static_assert(sizeof(CreatePayload) == 96);
    static_assert(sizeof(UpdateTransformPayload) <= 96);
    static_assert(sizeof(UpdateBoundsPayload) <= 96);
    static_assert(sizeof(SetVisibilityPayload) <= 96);
    static_assert(sizeof(SetAssetsPayload) <= 96);
    static_assert(sizeof(DestroyPayload) <= 96);
    static_assert(sizeof(UpdateParticlesPayload) <= 96);

    // as<T>() / store<T>() 往返。
    UpdateTransformPayload Payload;
    Payload.Epoch = 3;
    Payload.LocalToWorld = infra::Mat4f::identity();
    SceneCommand Command = SceneCommand::make(SceneCommand::EOp::UpdateTransform, 7, Payload);
    CHECK_EQ(Command.Slot, 7);
    CHECK(Command.Op == SceneCommand::EOp::UpdateTransform);

    UpdateTransformPayload const Read = Command.as<UpdateTransformPayload>();
    CHECK_EQ(Read.Epoch, 3);
    CHECK(Read.LocalToWorld == infra::Mat4f::identity());
    CHECK_EQ(commandEpoch(Command), 3);

    // store 改写后可再读出。
    SetVisibilityPayload VisibilityPayload;
    VisibilityPayload.Epoch = 5;
    VisibilityPayload.VisibilityMask = 0x3C;
    VisibilityPayload.Visible = 0;
    Command.store(VisibilityPayload);
    CHECK_EQ(Command.as<SetVisibilityPayload>().VisibilityMask, 0x3C);
    CHECK_EQ(Command.as<SetVisibilityPayload>().Visible, 0);
}

TEST_CASE(CreateHandshakeHandleValid)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());

    Proxy.create(EInstanceKind::StaticMesh, EInstanceFlags::Visible, scenetest::makeMesh(),
                 scenetest::makeBox({0.0f, 0.0f, -5.0f}, 1.0f),
                 scenetest::makeTransform({0.0f, 0.0f, -5.0f}));

    CHECK(!Proxy.isRefValid()); // 未 drain: 握手未完成

    Scene.drainCommands();

    CHECK(Proxy.isRefValid()); // 回填完成
    SceneInstanceRef const Ref = Proxy.ref();
    CHECK(Ref.Index >= 1);     // 槽 0 保留无效
    CHECK(Ref.Epoch >= 1);     // 世代 1 起步
    CHECK(Scene.isRefAlive(Ref));
    Scene.refitDynamicBvh();
}

TEST_CASE(DestroyInvalidatesOldHandle)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());
    SceneInstanceRef const Ref = scenetest::addBox(Scene, Proxy, {0.0f, 0.0f, -5.0f}, 1.0f);

    CHECK(Scene.isRefAlive(Ref));
    CHECK(Proxy.isRefValid());

    Proxy.destroy();
    CHECK(!Proxy.isRefValid()); // 游戏侧即刻失效

    Scene.drainCommands();
    Scene.refitDynamicBvh();
    CHECK(!Scene.isRefAlive(Ref)); // 渲染侧世代已推进: 旧句柄失效
}

TEST_CASE(SlotReuseDropsStaleCommands)
{
    RenderScene Scene;
    MeshRenderProxy ProxyA(Scene.commands());
    MeshRenderProxy ProxyB(Scene.commands());

    SceneInstanceRef const RefA = scenetest::addBox(Scene, ProxyA, {0.0f, 0.0f, -5.0f}, 1.0f);
    CHECK_EQ(RefA.Epoch, 1u); // 首槽世代 1 起步

    ProxyA.destroy();
    Scene.drainCommands();
    Scene.refitDynamicBvh();

    SceneInstanceRef const RefB = scenetest::addBox(Scene, ProxyB, {0.0f, 0.0f, -6.0f}, 1.0f);
    CHECK_EQ(RefB.Index, RefA.Index);     // 空闲链复用同槽
    CHECK_EQ(RefB.Epoch, RefA.Epoch + 1u); // 世代已推进

    // 陈旧命令(旧世代)经队列直达: 应被 drain 丢弃, B 的变换不被改写。
    UpdateTransformPayload StalePayload;
    StalePayload.Epoch = RefA.Epoch;
    StalePayload.LocalToWorld = scenetest::makeTransform({50.0f, 50.0f, 50.0f}).toMatrix();
    SceneCommand Stale = SceneCommand::make(SceneCommand::EOp::UpdateTransform, RefA.Index, StalePayload);
    CHECK(Scene.commands().tryPush(Stale));
    Scene.drainCommands();
    Scene.refitDynamicBvh();

    CHECK(scenetest::frontMatrix(Scene, RefB)
          == scenetest::makeTransform({0.0f, 0.0f, -6.0f}).toMatrix());
}

TEST_CASE(QueueFullTryPushFails)
{
    infra::MPMCQueue<SceneCommand, 4> Queue;
    UpdateParticlesPayload Payload;
    Payload.Epoch = 1;
    SceneCommand const Command = SceneCommand::make(SceneCommand::EOp::UpdateParticles, 1, Payload);

    for (int32_t Index = 0; Index < 4; ++Index) {
        SceneCommand Copy = Command;
        CHECK(Queue.tryPush(Copy)); // 容量 4: 前四次成功
    }
    SceneCommand Extra = Command;
    CHECK(!Queue.tryPush(Extra)); // 满 → 失败, 值完好(所有权未转移)

    CHECK(Queue.tryPop().has_value());
    CHECK(Queue.tryPush(Extra)); // 出队后恢复可写
}

TEST_CASE(ProxyUpdateOnlyOnActualChange)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());
    scenetest::addBox(Scene, Proxy, {0.0f, 0.0f, -5.0f}, 1.0f);
    CHECK(Scene.commands().isEmpty());

    infra::Transform const T0 = scenetest::makeTransform({1.0f, 0.0f, -5.0f});
    Proxy.update(T0); // 与初始变换不同: 入队
    CHECK_EQ(Scene.commands().getSize(), 1u);

    Proxy.update(T0); // 相同变换: 不产生命令
    CHECK_EQ(Scene.commands().getSize(), 1u);

    infra::Transform const T1 = scenetest::makeTransform({2.0f, 0.0f, -5.0f});
    Proxy.update(T1); // 实际变化: 入队
    CHECK_EQ(Scene.commands().getSize(), 2u);

    Scene.drainCommands();
    Scene.refitDynamicBvh();
    CHECK(scenetest::frontMatrix(Scene, Proxy.ref()) == T1.toMatrix());
}

TEST_CASE(SetVisibilityApplied)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());
    scenetest::addBox(Scene, Proxy, {0.0f, 0.0f, -5.0f}, 1.0f);

    Proxy.setVisibility(0, false);
    Scene.drainCommands();
    RSceneInstance const* Instance = Scene.tryGetInstance(Proxy.ref().Index);
    CHECK(Instance != nullptr);
    CHECK(!hasFlag(Instance->Flags, EInstanceFlags::Visible));
    CHECK_EQ(Instance->VisibilityMask, 0);

    Proxy.setVisibility(0x0F, true);
    Scene.drainCommands();
    Instance = Scene.tryGetInstance(Proxy.ref().Index);
    CHECK(Instance != nullptr);
    CHECK(hasFlag(Instance->Flags, EInstanceFlags::Visible));
    CHECK_EQ(Instance->VisibilityMask, 0x0F);
}

TEST_CASE(EndFrameKeepsFrontTransformAcrossSwap)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());
    scenetest::addBox(Scene, Proxy, {0.0f, 0.0f, -5.0f}, 1.0f);

    infra::Transform const T1 = scenetest::makeTransform({2.0f, 0.0f, -5.0f});
    Proxy.update(T1);
    Scene.drainCommands();
    Scene.refitDynamicBvh();
    CHECK(scenetest::frontMatrix(Scene, Proxy.ref()) == T1.toMatrix());

    Scene.endFrame(); // 换向: 命令两页同写 → Front 读值不丢
    CHECK(scenetest::frontMatrix(Scene, Proxy.ref()) == T1.toMatrix());

    infra::Transform const T2 = scenetest::makeTransform({3.0f, 1.0f, -5.0f});
    Proxy.update(T2);
    Scene.drainCommands();
    Scene.endFrame();
    CHECK(scenetest::frontMatrix(Scene, Proxy.ref()) == T2.toMatrix());
}

// 评审修复(C3)回归用例: 握手未完成即析构代理, 渲染线程随后 drain 在途
// Create —— 析构须等待握手回填完成才返回, drain 的 store 不会写已析构内存。
TEST_CASE(ProxyDestroyedBeforeHandshakeDrainSafe)
{
    RenderScene Scene;
    std::optional<std::thread> Drainer;
    {
        MeshRenderProxy Proxy(Scene.commands());
        Proxy.create(EInstanceKind::StaticMesh, EInstanceFlags::Visible, scenetest::makeMesh(),
                     scenetest::makeBox({0.0f, 0.0f, -5.0f}, 1.0f),
                     scenetest::makeTransform({0.0f, 0.0f, -5.0f}));
        CHECK(!Proxy.isRefValid()); // Create 在途: 握手未完成

        // 渲染线程角色: 与代理析构并发地 drain 在途 Create(握手回填)。
        Drainer.emplace([&Scene] { Scene.drainCommands(); });
        // 作用域结束触发析构: 修复后析构轮询握手单元格直至回填完成才返回,
        // 渲染线程在 store 之后不再触碰 RefCell → 无 UAF。
    }
    Drainer->join();
    // 消费析构在握手完成后补发的 Destroy(若 Drainer 未及排空)。
    Scene.drainCommands();
    Scene.refitDynamicBvh();

    // 槽位已归还: 首槽世代由 1 → 2, BVH 叶清空(不崩溃且不泄漏)。
    RSceneInstance const* Slot = Scene.tryGetInstance(1);
    CHECK(Slot != nullptr);
    CHECK_EQ(Slot->Epoch, 2u);
    CHECK(Slot->BvhLeaf == Bvh::InvalidNode);
}

// 评审修复(L9)回归用例: create-after-destroy 为 no-op, 不产生任何命令/实例。
TEST_CASE(CreateAfterDestroyIsNoOp)
{
    RenderScene Scene;
    MeshRenderProxy Proxy(Scene.commands());

    Proxy.destroy(); // 尚未创建即销毁: 置 Destroyed
    CHECK(Scene.commands().isEmpty());

    Proxy.create(EInstanceKind::StaticMesh, EInstanceFlags::Visible, scenetest::makeMesh(),
                 scenetest::makeBox({0.0f, 0.0f, -5.0f}, 1.0f),
                 scenetest::makeTransform({0.0f, 0.0f, -5.0f}));

    // 无命令入队, 槽位表保持空(仅从未分配, 无 [0] 哨兵 —— allocSlot 未被调用)。
    CHECK(Scene.commands().isEmpty());
    Scene.drainCommands();
    Scene.refitDynamicBvh();
    CHECK(Scene.instances().empty());
}
