#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// DebugDraw.hpp — 调试几何(线段列表)
// ============================================================================
//
// 帧内收集线段(直线/包围盒/视锥), 由 SceneRenderGraph 的调试 Pass 以
// LineList 拓扑绘制(scene_unlit 着色器, 法线恒 0 → 纯环境光 = 顶点色)。

#include <infra/math/Color.hpp>
#include <infra/math/Geometry.hpp>

#include <cstdint>
#include <vector>

namespace pictor::mirfak::scene {

struct DebugLine
{
    infra::Vec3f From{}, To{};
    infra::LinearColor4D Color{1.0f, 1.0f, 1.0f, 1.0f};
};

class PICTOR_CORE_API DebugDrawList
{
public:
    void clear() noexcept { Lines.clear(); }
    [[nodiscard]] bool empty() const noexcept { return Lines.empty(); }
    [[nodiscard]] std::vector<DebugLine> const& lines() const noexcept { return Lines; }

    void addLine(infra::Vec3f From, infra::Vec3f To, infra::LinearColor4D Color = {1.0f, 1.0f, 1.0f, 1.0f});
    void addAABB(infra::AABB const& Box, infra::LinearColor4D Color = {1.0f, 1.0f, 1.0f, 1.0f});
    void addFrustum(infra::Frustum const& Frustum, infra::LinearColor4D Color = {1.0f, 1.0f, 1.0f, 1.0f});
    void addGrid(float HalfExtent, float Step, infra::LinearColor4D Color = {0.3f, 0.3f, 0.3f, 1.0f});

private:
    std::vector<DebugLine> Lines;
};

} // namespace pictor::mirfak::scene
