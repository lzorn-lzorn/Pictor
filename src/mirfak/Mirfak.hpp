#pragma once
// ============================================================================
// Mirfak.hpp — mirfak 渲染器统一入口
// ============================================================================
//
// 引擎/游戏侧 #include <mirfak/Mirfak.hpp> 即得全部公共能力:
//   core      RenderService / RenderBackend / UploadManager / RenderSettings
//   rdg       帧图(RDG / RdgPlan / RdgExecutor)
//   shaders   着色器清单与模块缓存
//   material  材质模板/实例/绑定
//   scene     场景组件 / 几何体 / 调试绘制 / 网格注册表
//   render    SceneRenderGraph(帧编排)
//   ui        绘制协议 / 立即模式 / UI 渲染器
//   offline   离线会话 / 图像输出
//
// 依赖契约: mirfak 仅依赖 infra(Infra / Rhi / GenericPlatform)。

#include <infra/functions/Handle.hpp>
#include <infra/functions/HandlePool.hpp>
#include <mirfak/core/RenderSettings.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/core/TextureRegistry.hpp>
#include <mirfak/core/RenderBackend.hpp>
#include <mirfak/core/RenderService.hpp>

#include <mirfak/rdg/RDG.hpp>

#include <mirfak/shaders/ShaderManifest.hpp>
#include <mirfak/shaders/ShaderLibrary.hpp>

#include <mirfak/material/Material.hpp>
#include <mirfak/material/MaterialBinder.hpp>

#include <mirfak/scene/Scene.hpp>
#include <mirfak/scene/Primitives.hpp>
#include <mirfak/scene/DebugDraw.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/scene/RenderScene.hpp>

#include <mirfak/render/SceneRenderGraph.hpp>

#include <mirfak/ui/UI.hpp>
#include <mirfak/ui/Immediate.hpp>
#include <mirfak/ui/UIRenderer.hpp>

#include <mirfak/offline/ImageSink.hpp>
#include <mirfak/offline/OfflineSession.hpp>

// Mirfak API 接口

