#pragma once
// ============================================================================
// Culling.hpp — CPU 视锥剔除(W3): CullResult + cullParallel 接口
// ============================================================================
//
// 依据: 渲染线程数据表示与通道设计报告 §4.1 / §4.2。
// CullResult 为帧派生数据(不持久): 遍历 Dynamic/Static 两棵 BVH, 读 Front
// 变换页的叶包围盒与视锥求交, 过滤 Visible/Mask, 产出:
//   * VisibleSlots  —— 按 (RenderGroup, Mesh, Material) 排序, 排序后即 draw list;
//   * VisibleLights —— Kind == Light 的可见实例槽位(不参与上述排序);
//   * FrameNumber    —— 本结果对应的命令流帧号(RenderScene 内计数)。
//
// cullParallel: M2 起由 WorkerPool 并行(BVH 子树分桶 + 归并排序); 当前为
// 单线程正确版, 接口签名即为并行版目标签名 —— 并行实现只改本函数内部,
// 不改签名(见 Culling.cpp 的并行位注释)。

#include <cstdint>
#include <vector>

#include <mirfak/scene/Scene.hpp>

namespace pictor::mirfak::scene {

class RenderScene;

// ============================================================================
// CullResult — 帧派生剔除结果(报告 §4.1 字段照抄, M2/M4 直接消费)
// ============================================================================

struct CullResult
{
    std::vector<uint32_t> VisibleSlots;    // 排序后即 draw list
    std::vector<uint32_t> VisibleLights;
    uint64_t FrameNumber{0};
};

/**
 * @brief 并行剔除入口(当前: 单线程正确实现; 并行位预留)。
 * @param Scene 场景投影(渲染线程独占; 调用方须已 drainCommands + refitDynamicBvh)
 * @param Camera 相机(视锥经 viewProj(宽高比 1.0)提取 —— M2 帧视图接入后补真实宽高比)
 * @return 剔除结果(见 CullResult)
 */
[[nodiscard]] CullResult cullParallel(RenderScene const& Scene, CameraComponent const& Camera);

} // namespace pictor::mirfak::scene
