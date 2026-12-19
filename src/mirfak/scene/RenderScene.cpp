// ============================================================================
// RenderScene.cpp — 渲染线程场景投影(GPU 消费视图)
// ============================================================================
//
// apply() 消费 SceneSubmission(move 语义): 容器逐字段 move, 平凡类型
// (相机/大气/雾/天空)直接拷贝; Version 取自 Submission, 帧间可用版本号
// 跳过未变批次。

#include <mirfak/scene/RenderScene.hpp>

#include <utility>

namespace pictor::mirfak::scene {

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
    DebugLines = std::move(Submission.DebugLines);
    Version = Submission.Version;
}

} // namespace pictor::mirfak::scene
