// ============================================================================
// Scene.cpp — 场景描述层实现(相机矩阵 / 帧交换包)
// ============================================================================
//
// 相机约定(与 infra::Matrix 文档一致):
//   * 列向量约定 v' = M * v; 右手系, 摄像机看向 -Z;
//   * 透视/正交投影深度 0..1(Vulkan NDC), 且 proj() 对 [1][1] 取负做
//     Y 翻转 —— Vulkan 裁剪空间 Y 向下, 与窗口坐标方向一致;
//   * viewProj = proj * view(v' = P * V * v)。
//
// SceneSubmission::fromScene 做逐字段整拷贝(编辑器/离线路径), 版本号
// 由调用方在提交前写入(Scene 本身无版本概念, 此处保持 0)。

#include <mirfak/scene/Scene.hpp>

#include <algorithm>
#include <utility>

namespace pictor::mirfak::scene {

infra::Mat4f CameraComponent::view() const noexcept
{
    // 评审修复(L6): LookAt == Position 时 (Center-Eye).normalized() 产生 NaN
    // 方向向量, 整张视图矩阵被 NaN 污染(后续剔除/渲染全部失效)。检测零长度
    // 视线并回退: 视线无定义时保持原眼位、任取一个稳定朝向(此处 +Z 方向),
    // 保证矩阵数值有效(与 Vector::normalized 的 EpsilonSquared 判据一致)。
    if ((LookAt - Position).lengthSquared() <= infra::EpsilonSquared) {
        return infra::Mat4f::lookAt(Position, Position + infra::Vec3f {0.0f, 0.0f, 1.0f},
                                    infra::Vec3f {0.0f, 1.0f, 0.0f});
    }
    // lookAt 是 Mat4f 的静态工厂: Eye=Position, Center=LookAt, Up=(0,1,0)。
    return infra::Mat4f::lookAt(Position, LookAt, infra::Vec3f {0.0f, 1.0f, 0.0f});
}

infra::Mat4f CameraComponent::proj(float Aspect) const noexcept
{
    // 防御: 宽高比非法时回退 1.0, 避免除零。
    float const SafeAspect = Aspect > 0.0f ? Aspect : 1.0f;

    infra::Mat4f Result;
    if (Orthographic) {
        // 正交: OrthoSize 为半高, 半宽 = 半高 × 宽高比; Near/Far 为 -Z 方向正距离。
        float const HalfHeight = OrthoSize;
        float const HalfWidth = HalfHeight * SafeAspect;
        Result = infra::Mat4f::ortho(-HalfWidth, HalfWidth, -HalfHeight, HalfHeight, Near, Far);
    } else {
        // 透视: FovYRadians 为垂直视场角(弧度), 深度 0..1。
        Result = infra::Mat4f::perspective(FovYRadians, SafeAspect, Near, Far);
    }

    // Y 翻转(适配 Vulkan NDC): 仅取负 [1][1]。
    Result[1][1] = -Result[1][1];
    return Result;
}

infra::Mat4f CameraComponent::viewProj(float Aspect) const noexcept
{
    // 矩阵乘法顺序(列向量约定): v' = P * V * v。
    return proj(Aspect) * view();
}

SceneSubmission SceneSubmission::fromScene(Scene const& SceneIn, DebugDrawList DebugLines)
{
    SceneSubmission Result;
    Result.Meshes = SceneIn.Meshes;
    Result.Lights = SceneIn.Lights;
    Result.Camera = SceneIn.Camera;
    Result.Particles = SceneIn.Particles;
    Result.Atmosphere = SceneIn.Atmosphere;
    Result.Fog = SceneIn.Fog;
    Result.Sky = SceneIn.Sky;
    Result.Decals = SceneIn.Decals;
    Result.Probes = SceneIn.Probes;
    Result.Rain = SceneIn.Rain;
    Result.Ambient = SceneIn.Ambient;
    Result.DebugLines = std::move(DebugLines); // 评审修复(L7): 原实现丢弃调用方调试线段
    return Result; // Version 保持 0: 由提交方按需写入。
}

} // namespace pictor::mirfak::scene
