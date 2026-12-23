// ============================================================================
// CullingTests.cpp — W3 视锥剔除单测(纯 CPU)
// ============================================================================
//
// 覆盖(任务书 W3 完成标准):
//   视锥剔除集合正确性(内/外/近裁剪/远裁剪/相机后方);
//   排序键 (RenderGroup, Mesh, Material) 顺序正确;
//   光源实例入 VisibleLights; 可见性/掩码过滤;
//   cullParallel 与单线程 cull 结果一致。

#include "TestHarness.hpp"
#include "SceneTestHelpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <mirfak/scene/Culling.hpp>
#include <mirfak/scene/MeshRenderProxy.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/scene/Scene.hpp>

using namespace pictor::mirfak::scene;

// ----------------------------------------------------------------------------

TEST_CASE(FrustumCullingCorrectness)
{
    // 默认相机: (0,1.5,5) → (0,0.5,0), FOV 60°, Near 0.1 / Far 1000。
    RenderScene Scene;
    CameraComponent Camera;

    std::vector<std::unique_ptr<MeshRenderProxy>> Proxies;
    std::vector<SceneInstanceRef> Refs;

    auto Add = [&](infra::Vec3f const& Center, float Half) {
        Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
        Refs.push_back(scenetest::addBox(Scene, *Proxies.back(), Center, Half));
    };

    Add({0.0f, 0.5f, -2.0f}, 0.5f);    // A: 视锥内
    Add({30.0f, 0.5f, -2.0f}, 0.5f);   // B: 右侧远处(出右平面)
    Add({0.0f, 0.5f, 6.0f}, 0.5f);     // C: 相机后方(出近平面)
    Add({0.0f, 0.5f, -2000.0f}, 0.5f); // D: 出远平面
    Add({0.0f, 0.5f, 5.2f}, 0.1f);     // E: 近平面后(完全在相机背后)

    CullResult const Result = Scene.cull(Camera, 1.0f);
    CHECK_EQ(Result.VisibleSlots.size(), 1u);
    CHECK_EQ(Result.VisibleSlots[0], Refs[0].Index);
    CHECK(Result.VisibleLights.empty());
}

TEST_CASE(SortByRenderGroupMeshMaterial)
{
    RenderScene Scene;
    CameraComponent Camera; // 默认相机看向 -Z: 下列盒全在视锥内

    std::vector<std::unique_ptr<MeshRenderProxy>> Proxies;
    std::vector<SceneInstanceRef> Refs;

    // (RenderGroup, Mesh, Material) 组合打乱插入, 期望输出按键升序。
    auto Add = [&](uint16_t Group, MeshHandle Mesh, MaterialHandle Material, float Z) {
        Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
        std::array<MaterialHandle, 1> const Materials{Material};
        Refs.push_back(scenetest::addInstance(
            Scene, *Proxies.back(), EInstanceKind::StaticMesh, EInstanceFlags::Visible,
            Mesh, scenetest::makeBox({0.0f, 0.0f, Z}, 0.4f),
            scenetest::makeTransform({0.0f, 0.0f, Z}), Materials, 0xFF, Group));
    };

    MeshHandle const MeshA = scenetest::makeMesh(1);
    MeshHandle const MeshB = scenetest::makeMesh(2);
    MaterialHandle const MaterialA = scenetest::makeMaterial(1);
    MaterialHandle const MaterialB = scenetest::makeMaterial(2);

    Add(2, MeshA, MaterialB, -3.0f);
    Add(0, MeshB, MaterialA, -4.0f);
    Add(1, MeshB, MaterialB, -5.0f);
    Add(1, MeshA, MaterialA, -6.0f);
    Add(0, MeshA, MaterialB, -7.0f);
    Add(1, MeshA, MaterialA, -8.0f); // 与第 4 个同键: 槽位决胜(先建者槽位小)

    // 期望序: 键 (Group, Mesh, Material) 升序, 同键按槽位升序。
    std::vector<SceneInstanceRef> Expected = Refs;
    std::sort(Expected.begin(), Expected.end(),
              [&](SceneInstanceRef const& A, SceneInstanceRef const& B) {
                  RSceneInstance const& IA = *Scene.tryGetInstance(A.Index);
                  RSceneInstance const& IB = *Scene.tryGetInstance(B.Index);
                  if (IA.RenderGroup != IB.RenderGroup) {
                      return IA.RenderGroup < IB.RenderGroup;
                  }
                  if (IA.Mesh < IB.Mesh) {
                      return true;
                  }
                  if (IB.Mesh < IA.Mesh) {
                      return false;
                  }
                  MaterialHandle const MA = IA.MaterialCount > 0 ? IA.Materials[0] : MaterialHandle{};
                  MaterialHandle const MB = IB.MaterialCount > 0 ? IB.Materials[0] : MaterialHandle{};
                  if (MA < MB) {
                      return true;
                  }
                  if (MB < MA) {
                      return false;
                  }
                  return A.Index < B.Index;
              });

    CullResult const Result = Scene.cull(Camera, 1.0f);
    CHECK_EQ(Result.VisibleSlots.size(), Refs.size());
    for (size_t Index = 0; Index < Result.VisibleSlots.size(); ++Index) {
        CHECK_EQ(Result.VisibleSlots[Index], Expected[Index].Index);
    }
}

TEST_CASE(LightsGoToVisibleLights)
{
    RenderScene Scene;
    CameraComponent Camera;

    std::unique_ptr<MeshRenderProxy> MeshProxy = std::make_unique<MeshRenderProxy>(Scene.commands());
    std::unique_ptr<MeshRenderProxy> LightProxy = std::make_unique<MeshRenderProxy>(Scene.commands());

    SceneInstanceRef const MeshRef = scenetest::addBox(Scene, *MeshProxy, {0.0f, 0.5f, -3.0f}, 0.5f);
    SceneInstanceRef const LightRef = scenetest::addInstance(
        Scene, *LightProxy, EInstanceKind::Light, EInstanceFlags::Visible,
        scenetest::makeMesh(), scenetest::makeBox({0.0f, 0.5f, -3.0f}, 0.5f),
        scenetest::makeTransform({0.0f, 0.5f, -3.0f}));

    CullResult const Result = Scene.cull(Camera, 1.0f);
    CHECK_EQ(Result.VisibleSlots.size(), 1u);
    CHECK_EQ(Result.VisibleSlots[0], MeshRef.Index);
    CHECK_EQ(Result.VisibleLights.size(), 1u);
    CHECK_EQ(Result.VisibleLights[0], LightRef.Index);
}

TEST_CASE(VisibilityAndMaskFiltering)
{
    RenderScene Scene;
    CameraComponent Camera;

    std::vector<std::unique_ptr<MeshRenderProxy>> Proxies;
    std::vector<SceneInstanceRef> Refs;

    auto Add = [&](EInstanceFlags Flags, uint8_t Mask, infra::Vec3f const& Center) {
        Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
        Refs.push_back(scenetest::addInstance(Scene, *Proxies.back(), EInstanceKind::StaticMesh,
                                              Flags, scenetest::makeMesh(),
                                              scenetest::makeBox(Center, 0.5f),
                                              scenetest::makeTransform(Center), {}, Mask, 0));
    };

    Add(EInstanceFlags::Visible, 0xFF, {0.0f, 0.5f, -3.0f}); // 可见
    Add(EInstanceFlags::Visible, 0x00, {0.0f, 0.5f, -4.0f}); // 掩码全 0: 不可见
    Add(EInstanceFlags::None, 0xFF, {0.0f, 0.5f, -5.0f});    // 无 Visible: 不可见

    {
        CullResult const Result = Scene.cull(Camera, 1.0f);
        CHECK_EQ(Result.VisibleSlots.size(), 1u);
        CHECK_EQ(Result.VisibleSlots[0], Refs[0].Index);
    }

    // 恢复第三个实例的 Visible → 进入结果。
    Proxies[2]->setVisibility(0xFF, true);
    Scene.drainCommands();
    Scene.refitDynamicBvh();
    {
        CullResult const Result = Scene.cull(Camera, 1.0f);
        CHECK_EQ(Result.VisibleSlots.size(), 2u);
    }
}

TEST_CASE(CullParallelMatchesSingleThread)
{
    RenderScene Scene;
    CameraComponent Camera;

    std::vector<std::unique_ptr<MeshRenderProxy>> Proxies;
    for (int32_t Index = 0; Index < 500; ++Index) {
        Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
        float const X = static_cast<float>((Index % 25) - 12) * 2.0f;
        float const Y = static_cast<float>((Index / 25) % 20 - 10) * 0.5f;
        float const Z = -2.0f - static_cast<float>(Index / 500) * 2.0f;
        scenetest::addBox(Scene, *Proxies.back(), {X, Y, Z}, 0.4f);
    }

    CullResult const Single = Scene.cull(Camera, 1.0f);
    CullResult const Parallel = cullParallel(Scene, Camera, 1.0f);
    CHECK(Single.VisibleSlots == Parallel.VisibleSlots);
    CHECK(Single.VisibleLights == Parallel.VisibleLights);
    CHECK_EQ(Single.FrameNumber, Parallel.FrameNumber);
    CHECK(!Single.VisibleSlots.empty());
}

// 评审修复(H5)回归用例: cull 的宽高比不再固定 1.0。宽视口(16:9)下屏幕
// 左右边缘的实例在 Aspect=1.0 时会被错误剔除, 传入 16/9 后可见。
TEST_CASE(WideAspectKeepsScreenEdgeInstances)
{
    RenderScene Scene;
    // 相机在原点看向 -Z, FOV 60°(垂直): z = -5 处视锥半高 ≈ 2.887,
    // Aspect=1.0 时半宽同样 ≈ 2.887, 16:9 时半宽 ≈ 5.132。
    CameraComponent Camera;
    Camera.Position = infra::Vec3f{0.0f, 0.0f, 0.0f};
    Camera.LookAt = infra::Vec3f{0.0f, 0.0f, -1.0f};

    std::vector<std::unique_ptr<MeshRenderProxy>> Proxies;
    std::vector<SceneInstanceRef> Refs;
    auto Add = [&](infra::Vec3f const& Center, float Half) {
        Proxies.push_back(std::make_unique<MeshRenderProxy>(Scene.commands()));
        Refs.push_back(scenetest::addBox(Scene, *Proxies.back(), Center, Half));
    };

    Add({0.0f, 0.0f, -5.0f}, 0.5f);  // 中心: 两种宽高比均可见
    Add({4.0f, 0.0f, -5.0f}, 0.5f);  // 右边缘: 16:9 视锥内, 1:1 视锥外
    Add({-4.0f, 0.0f, -5.0f}, 0.5f); // 左边缘: 16:9 视锥内, 1:1 视锥外

    // 宽高比 1.0(旧行为): 两侧实例被错误剔除, 仅中心实例可见。
    CullResult const Square = Scene.cull(Camera, 1.0f);
    CHECK_EQ(Square.VisibleSlots.size(), 1u);
    CHECK_EQ(Square.VisibleSlots[0], Refs[0].Index);

    // 16:9(帧视图真实宽高比): 三个实例全部可见。
    CullResult const Wide = Scene.cull(Camera, 16.0f / 9.0f);
    CHECK_EQ(Wide.VisibleSlots.size(), 3u);
}
