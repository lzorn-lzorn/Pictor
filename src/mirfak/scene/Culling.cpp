// ============================================================================
// Culling.cpp — CPU 视锥剔除实现(W3, 单线程正确版)
// ============================================================================
//
// 并行位(WorkerPool 后置, 接口不变):
//   1) 视锥提取(Frustum::extractFromMatrix)在调用线程做一次;
//   2) Dynamic/Static 两棵树各拆根级子树桶, 经 infra::WorkerPool 并行遍历,
//      每桶产出局部 VisibleSlots/VisibleLights 向量;
//   3) 归并各桶结果后, 按 (RenderGroup, Mesh, Material) 稳定排序 —— 排序
//      键比较与 RenderScene::cull 完全一致, 保证单/并行结果集合与顺序相同。
// 当前实现直接委托 RenderScene::cull(遍历逻辑唯一权威来源, 避免两份剔除
// 语义漂移), 并行化时只替换本函数体。

#include <mirfak/scene/Culling.hpp>
#include <mirfak/scene/RenderScene.hpp>

namespace pictor::mirfak::scene {

CullResult cullParallel(RenderScene const& Scene, CameraComponent const& Camera)
{
    return Scene.cull(Camera);
}

} // namespace pictor::mirfak::scene
