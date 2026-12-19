#pragma once
// ============================================================================
// RenderScene.hpp — 渲染线程场景投影(GPU 消费视图)
// ============================================================================
//
// RenderScene 只持有渲染需要的投影(网格实例/灯光/相机/大气参数…),
// apply() 消费 SceneSubmission(move), 帧间版本号可跳过未变批次。
// 后续里程碑: GPU 剔除产出(indirect 参数)、灯光聚类网格、阴影级联等
// 派生结构在此按变更意图增量重建。

#include <cstdint>
#include <span>
#include <vector>

#include <mirfak/scene/Scene.hpp>

namespace pictor::mirfak::scene {

class RenderScene
{
public:
    RenderScene() = default;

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
    [[nodiscard]] DebugDrawList const& debugLines() const noexcept { return DebugLines; }

    [[nodiscard]] uint64_t version() const noexcept { return Version; }

private:
    std::vector<MeshComponent> Meshes;
    std::vector<LightComponent> Lights;
    CameraComponent Camera;
    std::vector<ParticleSystemComponent> Particles;
    AtmosphereComponent Atmosphere;
    FogComponent Fog;
    SkyComponent Sky;
    std::vector<DecalComponent> Decals;
    std::vector<ReflectionProbeComponent> Probes;
    DebugDrawList DebugLines;
    uint64_t Version{0};
};

} // namespace pictor::mirfak::scene
