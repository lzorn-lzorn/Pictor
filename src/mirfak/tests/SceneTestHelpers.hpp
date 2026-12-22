#pragma once
// ============================================================================
// SceneTestHelpers.hpp — 场景单测公共辅助(建实例/随机盒/同步流水)
// ============================================================================
//
// 单测约定(与渲染线程帧内顺序一致):
//   addInstance: create() → drainCommands() → flushPending() → drainCommands()
//                → refitDynamicBvh() —— 握手回填 + 缓冲状态补齐 + BVH 就绪;
//   cull 前置: drainCommands + refitDynamicBvh 已完成(测试内始终遵守)。

#include <cstdint>
#include <span>

#include <mirfak/scene/MeshRenderProxy.hpp>
#include <mirfak/scene/RenderScene.hpp>
#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/SceneCommand.hpp>

namespace scenetest {

// 辅助函数内直接使用场景/材质层类型名(不写全限定, 与生产代码风格一致)。
using namespace pictor::mirfak::scene;

/** @brief 造一个非空网格句柄(值语义, 无真实 GPU 网格)。 */
inline MeshHandle makeMesh(uint32_t Index = 1)
{
    return MeshHandle{Index, 1};
}

/** @brief 造一个材质句柄(值语义)。 */
inline MaterialHandle makeMaterial(uint32_t Index = 1)
{
    return MaterialHandle{Index, 1};
}

/** @brief 平移变换(旋转/缩放取默认)。 */
inline infra::Transform makeTransform(infra::Vec3f const& Position)
{
    infra::Transform TransformValue;
    TransformValue.Position = Position;
    return TransformValue;
}

/** @brief 中心 + 半边长包围盒。 */
inline infra::AABB makeBox(infra::Vec3f const& Center, float HalfExtent)
{
    infra::Vec3f const Half(HalfExtent);
    return infra::AABB{Center - Half, Center + Half};
}

/**
 * @brief 建实例并走完同步流水(握手 → 补齐 → refit)。
 * @return 有效句柄
 */
inline SceneInstanceRef addInstance(RenderScene& Scene, MeshRenderProxy& Proxy,
                                    EInstanceKind Kind, EInstanceFlags Flags, MeshHandle Mesh,
                                    infra::AABB const& LocalBounds, infra::Transform const& LocalToWorld,
                                    std::span<MaterialHandle const> Materials = {},
                                    uint8_t VisibilityMask = 0xFF, uint16_t RenderGroup = 0)
{
    Proxy.create(Kind, Flags, Mesh, LocalBounds, LocalToWorld, Materials, VisibilityMask, RenderGroup);
    Scene.drainCommands();
    Proxy.flushPending();
    Scene.drainCommands();
    Scene.refitDynamicBvh();
    return Proxy.ref();
}

/** @brief 便捷版: 可见动态网格实例。 */
inline SceneInstanceRef addBox(RenderScene& Scene, MeshRenderProxy& Proxy,
                               infra::Vec3f const& Center, float HalfExtent,
                               MeshHandle Mesh = makeMesh(), uint16_t RenderGroup = 0)
{
    return addInstance(Scene, Proxy, EInstanceKind::StaticMesh, EInstanceFlags::Visible,
                       Mesh, makeBox(Center, HalfExtent), makeTransform(Center),
                       {}, 0xFF, RenderGroup);
}

/** @brief 实例槽位坐标读取(测试断言用)。 */
inline infra::Mat4f frontMatrix(RenderScene const& Scene, SceneInstanceRef Ref)
{
    RSceneInstance const* Instance = Scene.tryGetInstance(Ref.Index);
    return Scene.frontTransform(Instance->TransformPage, Instance->TransformSlot);
}

} // namespace scenetest
