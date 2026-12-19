// ============================================================================
// SceneTests.cpp — mirfak 场景子系统 CPU 测试(不创建设备)
// ============================================================================
//
// 覆盖: 相机矩阵(view/proj/viewProj)、基础图元(立方体/UV 球/二十面体球/
// 平面/bounds)、DebugDraw 线段列表、RenderScene::apply(move 语义)、
// SceneSubmission::fromScene(整拷贝)。全部为纯 CPU 计算, 无 RHI 设备参与。

#include "TestFramework.h"

#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/scene/Primitives.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mirfakScene = pictor::mirfak::scene;

namespace
{
    // 从顶点取位置/法线(便于三角形级检查)。
    infra::Vec3f positionOf(mirfakScene::VertexPositionNormalColor const& V)
    {
        return infra::Vec3f {V.PositionX, V.PositionY, V.PositionZ};
    }

    infra::Vec3f normalOf(mirfakScene::VertexPositionNormalColor const& V)
    {
        return infra::Vec3f {V.NormalX, V.NormalY, V.NormalZ};
    }

    // 对立方体(每面独立法线 = 面法线)做严格检查:
    //   * 绕序法线 cross(B-A, C-A) 与三角形质心方向同向(外表面 CCW);
    //   * 存储法线与绕序法线严格同向(单位化后点积 ≈ 1, 硬边法线即面法线)。
    void checkCubeWinding(mirfakScene::PrimitiveMesh const& Mesh)
    {
        PICTOR_CHECK_EQ(Mesh.Indices.size() % 3, size_t {0});
        for (size_t I = 0; I + 2 < Mesh.Indices.size(); I += 3) {
            infra::Vec3f const A = positionOf(Mesh.Vertices[Mesh.Indices[I]]);
            infra::Vec3f const B = positionOf(Mesh.Vertices[Mesh.Indices[I + 1]]);
            infra::Vec3f const C = positionOf(Mesh.Vertices[Mesh.Indices[I + 2]]);
            infra::Vec3f const FaceNormal = infra::Vec3f::cross(B - A, C - A);
            infra::Vec3f const Centroid = (A + B + C) / 3.0f;

            // 面法线与质心方向同向 → 从外侧看为 CCW(体中心在原点)。
            PICTOR_CHECK(FaceNormal.dot(Centroid) > 0.0f);
            // 绕序法线与存储法线一致(cube 每面法线 = 面法线)。
            infra::Vec3f const Stored = normalOf(Mesh.Vertices[Mesh.Indices[I]]);
            PICTOR_CHECK(FaceNormal.normalized().dot(Stored) > 0.999f);
        }
    }

    // 对球类网格(顶点法线 = 径向, 与三角形面法线并不严格重合)做宽松检查:
    //   * 绕序 CCW: cross(B-A, C-A) · 质心方向 > 0;
    //   * 存储法线朝外: 与质心方向同向。
    // 极点处三角形退化为零面积(A、B 重合), 跳过。
    void checkSphereWinding(mirfakScene::PrimitiveMesh const& Mesh)
    {
        PICTOR_CHECK_EQ(Mesh.Indices.size() % 3, size_t {0});
        for (size_t I = 0; I + 2 < Mesh.Indices.size(); I += 3) {
            infra::Vec3f const A = positionOf(Mesh.Vertices[Mesh.Indices[I]]);
            infra::Vec3f const B = positionOf(Mesh.Vertices[Mesh.Indices[I + 1]]);
            infra::Vec3f const C = positionOf(Mesh.Vertices[Mesh.Indices[I + 2]]);
            infra::Vec3f const FaceNormal = infra::Vec3f::cross(B - A, C - A);
            if (FaceNormal.lengthSquared() <= 1e-12f) {
                continue; // 极点退化三角形(零面积)
            }
            infra::Vec3f const Centroid = (A + B + C) / 3.0f;
            PICTOR_CHECK(FaceNormal.dot(Centroid) > 0.0f);
            infra::Vec3f const Stored = normalOf(Mesh.Vertices[Mesh.Indices[I]]);
            PICTOR_CHECK(Stored.dot(Centroid) > 0.0f);
        }
    }

    // 二十面体球: 每个三角形都是球面等边三角形(细分保持等边性),
    // 绕序法线与质心方向严格平行(浮点精度内) —— 强于符号检查。
    void checkIcosphereWinding(mirfakScene::PrimitiveMesh const& Mesh)
    {
        PICTOR_CHECK_EQ(Mesh.Indices.size() % 3, size_t {0});
        for (size_t I = 0; I + 2 < Mesh.Indices.size(); I += 3) {
            infra::Vec3f const A = positionOf(Mesh.Vertices[Mesh.Indices[I]]);
            infra::Vec3f const B = positionOf(Mesh.Vertices[Mesh.Indices[I + 1]]);
            infra::Vec3f const C = positionOf(Mesh.Vertices[Mesh.Indices[I + 2]]);
            infra::Vec3f const FaceNormal = infra::Vec3f::cross(B - A, C - A).normalized();
            infra::Vec3f const Centroid = (A + B + C).normalized();
            PICTOR_CHECK(FaceNormal.dot(Centroid) > 0.9999f);
        }
    }

    // 全部顶点法线单位长。
    void checkUnitNormals(mirfakScene::PrimitiveMesh const& Mesh)
    {
        for (mirfakScene::VertexPositionNormalColor const& V : Mesh.Vertices) {
            PICTOR_CHECK_NEAR(std::sqrt(V.NormalX * V.NormalX + V.NormalY * V.NormalY + V.NormalZ * V.NormalZ), 1.0, 1e-4);
        }
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 相机: view / proj / viewProj
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_CameraViewMapsEyeToOrigin)
{
    mirfakScene::CameraComponent Camera;
    Camera.Position = infra::Vec3f {0.0f, 0.0f, 5.0f};
    Camera.LookAt = infra::Vec3f {0.0f, 0.0f, 0.0f};
    Camera.FovYRadians = 60.0f * infra::DegreesToRadians;
    Camera.Near = 0.1f;
    Camera.Far = 1000.0f;

    infra::Mat4f const View = Camera.view();

    // 眼睛位置映射到视图空间原点。
    infra::Vec4f const EyeView = View * infra::Vec4f {0.0f, 0.0f, 5.0f, 1.0f};
    PICTOR_CHECK_NEAR(EyeView.x(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(EyeView.y(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(EyeView.z(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(EyeView.w(), 1.0, 1e-5);

    // 注视中心落在视图空间 -Z、距离 5。
    infra::Vec4f const CenterView = View * infra::Vec4f {0.0f, 0.0f, 0.0f, 1.0f};
    PICTOR_CHECK_NEAR(CenterView.x(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(CenterView.y(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(CenterView.z(), -5.0, 1e-4);

    // 视图空间基: 该姿态下旋转部分为单位阵(右手系: 侧=+X, 上=+Y, 前=-Z)。
    PICTOR_CHECK_NEAR(View[0][0], 1.0, 1e-5);
    PICTOR_CHECK_NEAR(View[1][1], 1.0, 1e-5);
    PICTOR_CHECK_NEAR(View[2][2], 1.0, 1e-5);
    PICTOR_CHECK_NEAR(View[2][3], -5.0, 1e-4);
}

PICTOR_TEST_CASE(Scene_CameraProjFlipsYAndMatchesFactories)
{
    mirfakScene::CameraComponent Camera;
    Camera.Position = infra::Vec3f {0.0f, 0.0f, 5.0f};
    Camera.LookAt = infra::Vec3f {0.0f, 0.0f, 0.0f};
    Camera.FovYRadians = 60.0f * infra::DegreesToRadians;
    Camera.Near = 0.1f;
    Camera.Far = 1000.0f;

    // 透视分支: 除 [1][1] 取负(Y 翻转, Vulkan NDC)外与 perspective 工厂一致。
    infra::Mat4f const Proj = Camera.proj(1.0f);
    infra::Mat4f const Reference = infra::Mat4f::perspective(Camera.FovYRadians, 1.0f, Camera.Near, Camera.Far);
    PICTOR_CHECK(Proj[1][1] < 0.0f);
    PICTOR_CHECK_NEAR(Proj[0][0], Reference[0][0], 1e-5);
    PICTOR_CHECK_NEAR(Proj[1][1], -Reference[1][1], 1e-5);
    PICTOR_CHECK_NEAR(Proj[2][2], Reference[2][2], 1e-5);
    PICTOR_CHECK_NEAR(Proj[2][3], Reference[2][3], 1e-5);
    PICTOR_CHECK_NEAR(Proj[3][2], Reference[3][2], 1e-5);
    PICTOR_CHECK_NEAR(Proj[0][0], 1.0f / std::tan(30.0f * infra::DegreesToRadians), 1e-5);

    // 正交分支: OrthoSize 为半高, 半宽 = 半高 × Aspect; 同样带 Y 翻转。
    Camera.Orthographic = true;
    Camera.OrthoSize = 5.0f;
    infra::Mat4f const Ortho = Camera.proj(2.0f);
    PICTOR_CHECK_NEAR(Ortho[0][0], 2.0f / (10.0f - (-10.0f)), 1e-6);   // 2/(R-L)
    PICTOR_CHECK(Ortho[1][1] < 0.0f);
    PICTOR_CHECK_NEAR(Ortho[1][1], -2.0f / (5.0f - (-5.0f)), 1e-6);    // -2/(T-B)
    PICTOR_CHECK_NEAR(Ortho[0][3], 0.0, 1e-6);
    PICTOR_CHECK_NEAR(Ortho[1][3], 0.0, 1e-6);
}

PICTOR_TEST_CASE(Scene_CameraViewProjMatchesHandComputation)
{
    mirfakScene::CameraComponent Camera;
    Camera.Position = infra::Vec3f {0.0f, 0.0f, 5.0f};
    Camera.LookAt = infra::Vec3f {0.0f, 0.0f, 0.0f};
    Camera.FovYRadians = 60.0f * infra::DegreesToRadians;
    Camera.Near = 0.1f;
    Camera.Far = 1000.0f;

    // viewProj = proj * view(v' = P*V*v): 采样点 (1, 2, 0) 手算。
    //   视图空间: (1, 2, -5)(该姿态下旋转为单位阵);
    //   裁剪空间: x = f·1, y = -f·2(Y 翻转), z = F·(N-5)/(N-F), w = 5,
    //   其中 f = 1/tan(30°), F = Far, N = Near。
    float const F = 1.0f / std::tan(30.0f * infra::DegreesToRadians);
    float const N = Camera.Near;
    float const Far = Camera.Far;
    float const ZClip = Far * (N - 5.0f) / (N - Far);

    infra::Mat4f const ViewProj = Camera.viewProj(1.0f);
    infra::Vec4f const Clip = ViewProj * infra::Vec4f {1.0f, 2.0f, 0.0f, 1.0f};
    PICTOR_CHECK_NEAR(Clip.x(), F, 1e-4);
    PICTOR_CHECK_NEAR(Clip.y(), -2.0f * F, 1e-4);
    PICTOR_CHECK_NEAR(Clip.z(), ZClip, 1e-3);
    PICTOR_CHECK_NEAR(Clip.w(), 5.0f, 1e-4);

    // 中心点: 视图 (0,0,-5) → x/y = 0, z = F(N-5)/(N-F), w = 5。
    infra::Vec4f const CenterClip = ViewProj * infra::Vec4f {0.0f, 0.0f, 0.0f, 1.0f};
    PICTOR_CHECK_NEAR(CenterClip.x(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(CenterClip.y(), 0.0, 1e-5);
    PICTOR_CHECK_NEAR(CenterClip.z(), ZClip, 1e-3);
    PICTOR_CHECK_NEAR(CenterClip.w(), 5.0f, 1e-4);
}

// ---------------------------------------------------------------------------
// 2. 立方体
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_MakeCubeCountsWindingNormals)
{
    auto const Cube = mirfakScene::makeCube(0.5f);

    // 6 面 × 4 顶点 = 24; 6 面 × 6 索引 = 36。
    PICTOR_CHECK_EQ(Cube.Vertices.size(), size_t {24});
    PICTOR_CHECK_EQ(Cube.Indices.size(), size_t {36});

    // 索引合法。
    for (uint32_t I : Cube.Indices) {
        PICTOR_CHECK(I < Cube.Vertices.size());
    }

    // 绕序 CCW(面法线与质心同向)+ 法线单位长。
    checkCubeWinding(Cube);
    checkUnitNormals(Cube);
}

// ---------------------------------------------------------------------------
// 3. UV 球
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_MakeUVSphereCountsIndicesNormals)
{
    uint32_t const Sectors = 24;
    uint32_t const Rings = 16;
    auto const Sphere = mirfakScene::makeUVSphere(Sectors, Rings, 0.5f);

    // (Rings+1) × (Sectors+1) 顶点; Rings × Sectors 四边形 × 6 索引。
    PICTOR_CHECK_EQ(Sphere.Vertices.size(), size_t {(Sectors + 1) * (Rings + 1)});
    PICTOR_CHECK_EQ(Sphere.Indices.size(), size_t {Sectors * Rings * 6});

    // 索引全部合法。
    for (uint32_t I : Sphere.Indices) {
        PICTOR_CHECK(I < Sphere.Vertices.size());
    }

    // 法线 = 归一化位置, 单位长且指向外。
    checkUnitNormals(Sphere);
    for (mirfakScene::VertexPositionNormalColor const& V : Sphere.Vertices) {
        infra::Vec3f const P = positionOf(V);
        infra::Vec3f const N = normalOf(V);
        PICTOR_CHECK_NEAR(N.x(), P.x() / 0.5f, 1e-4);
        PICTOR_CHECK_NEAR(N.y(), P.y() / 0.5f, 1e-4);
        PICTOR_CHECK_NEAR(N.z(), P.z() / 0.5f, 1e-4);
    }

    // 绕序兜底(极点处三角形退化, 跳过零面积)。
    checkSphereWinding(Sphere);
}

// ---------------------------------------------------------------------------
// 4. 二十面体球
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_MakeIcosphereCountsBySubdivision)
{
    // 细分 0: 12 顶点 / 20 面。
    auto const Ico0 = mirfakScene::makeIcosphere(0, 1.0f);
    PICTOR_CHECK_EQ(Ico0.Vertices.size(), size_t {12});
    PICTOR_CHECK_EQ(Ico0.Indices.size(), size_t {20 * 3});

    // 细分 1: 每条边取中点 → 12 + 30 边 = 42 顶点, 20 × 4 = 80 面。
    auto const Ico1 = mirfakScene::makeIcosphere(1, 1.0f);
    PICTOR_CHECK_EQ(Ico1.Vertices.size(), size_t {42});
    PICTOR_CHECK_EQ(Ico1.Indices.size(), size_t {80 * 3});

    // 索引合法 + 法线单位长 + 绕序 CCW(细分保持定向)。
    for (uint32_t I : Ico0.Indices) {
        PICTOR_CHECK(I < Ico0.Vertices.size());
    }
    for (uint32_t I : Ico1.Indices) {
        PICTOR_CHECK(I < Ico1.Vertices.size());
    }
    checkUnitNormals(Ico0);
    checkUnitNormals(Ico1);
    // 细分 0: 每个面都是球面等边三角形 → 绕序法线与质心方向严格平行。
    checkIcosphereWinding(Ico0);
    // 细分 1: 角部三角形为等腰(半边长 ≠ 中点间弦长), 仅验证绕序符号。
    checkSphereWinding(Ico1);

    // 细分 2: 顶点/面数按 42 + 120 边 = 162、80 × 4 = 320 面(佐证递推)。
    auto const Ico2 = mirfakScene::makeIcosphere(2, 1.0f);
    PICTOR_CHECK_EQ(Ico2.Vertices.size(), size_t {162});
    PICTOR_CHECK_EQ(Ico2.Indices.size(), size_t {320 * 3});
}

// ---------------------------------------------------------------------------
// 5. 平面
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_MakePlaneCountsAndNormal)
{
    auto const Plane = mirfakScene::makePlane(10.0f);

    PICTOR_CHECK_EQ(Plane.Vertices.size(), size_t {4});
    PICTOR_CHECK_EQ(Plane.Indices.size(), size_t {6});

    for (uint32_t I : Plane.Indices) {
        PICTOR_CHECK(I < Plane.Vertices.size());
    }

    // 法线 +Y; 顶点位于 XZ 平面(y = 0)。
    for (mirfakScene::VertexPositionNormalColor const& V : Plane.Vertices) {
        PICTOR_CHECK_NEAR(V.NormalX, 0.0, 1e-6);
        PICTOR_CHECK_NEAR(V.NormalY, 1.0, 1e-6);
        PICTOR_CHECK_NEAR(V.NormalZ, 0.0, 1e-6);
        PICTOR_CHECK_NEAR(V.PositionY, 0.0, 1e-6);
    }

    // 绕序使叉积 = +Y。
    for (size_t I = 0; I + 2 < Plane.Indices.size(); I += 3) {
        infra::Vec3f const A = positionOf(Plane.Vertices[Plane.Indices[I]]);
        infra::Vec3f const B = positionOf(Plane.Vertices[Plane.Indices[I + 1]]);
        infra::Vec3f const C = positionOf(Plane.Vertices[Plane.Indices[I + 2]]);
        infra::Vec3f const FaceNormal = infra::Vec3f::cross(B - A, C - A).normalized();
        PICTOR_CHECK_NEAR(FaceNormal.x(), 0.0, 1e-5);
        PICTOR_CHECK_NEAR(FaceNormal.y(), 1.0, 1e-5);
        PICTOR_CHECK_NEAR(FaceNormal.z(), 0.0, 1e-5);
    }
}

// ---------------------------------------------------------------------------
// 6. 包围盒
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_ComputeBoundsMatchesExtents)
{
    float const H = 0.75f;
    auto const Cube = mirfakScene::makeCube(H);
    PICTOR_CHECK_NEAR(Cube.Bounds.Min.x(), -H, 1e-6);
    PICTOR_CHECK_NEAR(Cube.Bounds.Min.y(), -H, 1e-6);
    PICTOR_CHECK_NEAR(Cube.Bounds.Min.z(), -H, 1e-6);
    PICTOR_CHECK_NEAR(Cube.Bounds.Max.x(), H, 1e-6);
    PICTOR_CHECK_NEAR(Cube.Bounds.Max.y(), H, 1e-6);
    PICTOR_CHECK_NEAR(Cube.Bounds.Max.z(), H, 1e-6);

    // 平面: XZ 上 ±H, Y = 0。
    auto const Plane = mirfakScene::makePlane(10.0f);
    PICTOR_CHECK_NEAR(Plane.Bounds.Min.x(), -10.0f, 1e-5);
    PICTOR_CHECK_NEAR(Plane.Bounds.Max.x(), 10.0f, 1e-5);
    PICTOR_CHECK_NEAR(Plane.Bounds.Min.y(), 0.0f, 1e-6);
    PICTOR_CHECK_NEAR(Plane.Bounds.Max.y(), 0.0f, 1e-6);
    PICTOR_CHECK_NEAR(Plane.Bounds.Min.z(), -10.0f, 1e-5);
    PICTOR_CHECK_NEAR(Plane.Bounds.Max.z(), 10.0f, 1e-5);
}

// ---------------------------------------------------------------------------
// 7. DebugDraw
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_DebugDrawAABBAddsTwelveEdges)
{
    mirfakScene::DebugDrawList List;
    infra::AABB const Box {infra::Vec3f {-1.0f, -2.0f, -3.0f}, infra::Vec3f {1.0f, 2.0f, 3.0f}};
    List.addAABB(Box);
    PICTOR_CHECK_EQ(List.lines().size(), size_t {12});
    List.clear();
    PICTOR_CHECK(List.empty());
}

PICTOR_TEST_CASE(Scene_DebugDrawFrustumAddsTwelveEdges)
{
    // 由裁剪矩阵提取视锥(6 平面)并绘制: 有限远平面, 8 角点 + 12 条边。
    infra::Mat4f const Clip =
        infra::Mat4f::perspective(60.0f * infra::DegreesToRadians, 1.0f, 0.1f, 100.0f);
    infra::Frustum const Frustum = infra::Frustum::extractFromMatrix(Clip);

    mirfakScene::DebugDrawList List;
    List.addFrustum(Frustum);
    PICTOR_CHECK_EQ(List.lines().size(), size_t {12});
}

PICTOR_TEST_CASE(Scene_DebugDrawGridOddCountAndSymmetric)
{
    mirfakScene::DebugDrawList List;
    List.addGrid(10.0f, 5.0f);

    // 每方向 2H/Step+1 = 5 条(奇数), 总 10 条。
    PICTOR_CHECK_EQ(List.lines().size(), size_t {10});

    // 按方向分组: 平行于 Z 的线(From.x == To.x)。
    std::vector<float> Xs;
    std::vector<float> Zs;
    for (mirfakScene::DebugLine const& L : List.lines()) {
        if (L.From.x() == L.To.x()) {
            Xs.push_back(L.From.x());
        } else {
            Zs.push_back(L.From.z());
        }
    }
    PICTOR_CHECK_EQ(Xs.size(), size_t {5});
    PICTOR_CHECK_EQ(Zs.size(), size_t {5});

    // 每方向条数为奇数(2H/Step+1, Step 整除 H 时)。
    PICTOR_CHECK_EQ(Xs.size() % 2, size_t {1});
    PICTOR_CHECK_EQ(Zs.size() % 2, size_t {1});

    // 关于原点对称: 排序后 Xs[i] = -Xs[N-1-i]; 中心线过原点。
    std::sort(Xs.begin(), Xs.end());
    std::sort(Zs.begin(), Zs.end());
    PICTOR_CHECK_NEAR(Xs.front(), -10.0f, 1e-5);
    PICTOR_CHECK_NEAR(Xs.back(), 10.0f, 1e-5);
    PICTOR_CHECK_NEAR(Xs[Xs.size() / 2], 0.0f, 1e-5);
    for (size_t I = 0; I < Xs.size(); ++I) {
        PICTOR_CHECK_NEAR(Xs[I], -Xs[Xs.size() - 1 - I], 1e-5);
        PICTOR_CHECK_NEAR(Zs[I], -Zs[Zs.size() - 1 - I], 1e-5);
    }

    // 非法参数防御: 步长 ≤ 0 不产生线。
    mirfakScene::DebugDrawList Bad;
    Bad.addGrid(10.0f, 0.0f);
    PICTOR_CHECK(Bad.empty());
}

// ---------------------------------------------------------------------------
// 8. RenderScene::apply(move 语义)
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_RenderSceneApplyMovesSubmission)
{
    mirfakScene::SceneSubmission Submission;
    Submission.Meshes.resize(3);
    Submission.Lights.resize(2);
    Submission.Particles.resize(1);
    Submission.Decals.resize(4);
    Submission.Probes.resize(2);
    Submission.Camera.Position = infra::Vec3f {1.0f, 2.0f, 3.0f};
    Submission.Version = 42;

    mirfakScene::RenderScene Render;
    Render.apply(std::move(Submission));

    // 各 span 尺寸正确、相机与版本传递。
    PICTOR_CHECK_EQ(Render.meshes().size(), size_t {3});
    PICTOR_CHECK_EQ(Render.lights().size(), size_t {2});
    PICTOR_CHECK_EQ(Render.particles().size(), size_t {1});
    PICTOR_CHECK_EQ(Render.decals().size(), size_t {4});
    PICTOR_CHECK_EQ(Render.probes().size(), size_t {2});
    PICTOR_CHECK_NEAR(Render.camera().Position.x(), 1.0f, 0.0);
    PICTOR_CHECK_NEAR(Render.camera().Position.y(), 2.0f, 0.0);
    PICTOR_CHECK_NEAR(Render.camera().Position.z(), 3.0f, 0.0);
    PICTOR_CHECK_EQ(Render.version(), uint64_t {42});

    // 容器被 move 消费; 标量 Version 保留原值(平凡拷贝)。
    PICTOR_CHECK_EQ(Submission.Meshes.size(), size_t {0});
    PICTOR_CHECK_EQ(Submission.Lights.size(), size_t {0});
    PICTOR_CHECK_EQ(Submission.Version, uint64_t {42});
}

// ---------------------------------------------------------------------------
// 9. SceneSubmission::fromScene(整拷贝)
// ---------------------------------------------------------------------------

PICTOR_TEST_CASE(Scene_SceneSubmissionFromSceneCopiesFields)
{
    mirfakScene::Scene Source;
    Source.Meshes.resize(2);
    Source.Lights.resize(3);
    Source.Particles.resize(1);
    Source.Decals.resize(5);
    Source.Probes.resize(4);
    Source.Camera.Position = infra::Vec3f {4.0f, 5.0f, 6.0f};
    Source.Atmosphere.Enabled = true;
    Source.Fog.Density = 0.01f;
    Source.Sky.Atmosphere = false;

    auto const Submission = mirfakScene::SceneSubmission::fromScene(Source);

    // 字段一致(逐字段整拷贝)。
    PICTOR_CHECK_EQ(Submission.Meshes.size(), Source.Meshes.size());
    PICTOR_CHECK_EQ(Submission.Lights.size(), Source.Lights.size());
    PICTOR_CHECK_EQ(Submission.Particles.size(), Source.Particles.size());
    PICTOR_CHECK_EQ(Submission.Decals.size(), Source.Decals.size());
    PICTOR_CHECK_EQ(Submission.Probes.size(), Source.Probes.size());
    PICTOR_CHECK_NEAR(Submission.Camera.Position.x(), 4.0f, 0.0);
    PICTOR_CHECK_NEAR(Submission.Camera.Position.y(), 5.0f, 0.0);
    PICTOR_CHECK_NEAR(Submission.Camera.Position.z(), 6.0f, 0.0);
    PICTOR_CHECK(Submission.Atmosphere.Enabled);
    PICTOR_CHECK_NEAR(Submission.Fog.Density, 0.01f, 0.0);
    PICTOR_CHECK(!Submission.Sky.Atmosphere);

    // 源未被修改; 提交包版本号初始为 0(Scene 无版本概念)。
    PICTOR_CHECK_EQ(Source.Meshes.size(), size_t {2});
    PICTOR_CHECK_EQ(Submission.Version, uint64_t {0});
}
