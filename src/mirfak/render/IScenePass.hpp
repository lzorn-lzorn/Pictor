#pragma once
// ============================================================================
// IScenePass.hpp — 场景帧 Pass 注册表(声明期接口)
// ============================================================================
//
// SceneRenderGraph::build 先创建共享资源(SceneColor/Depth/ShadowMap/Bloom
// ping-pong/Backbuffer 导入), 再按注册序依次调用各 Pass 的 declare():
//   * declare 内声明资源访问(read/write)并 add*Pass;
//   * 执行回调只捕获 Impl 指针(RdgPlan 跨帧缓存兼容, 见 SceneRenderGraph.cpp
//     文件头注释), 每帧数据经 SceneRenderGraph::Impl::Build 构建期写入、
//     执行期只读。
//
// 注册序(Impl::registerPasses):
//   WhiteUploadPass → ShadowPass → CullClearPass → CullPass → ClusterPass →
//   GeometryPass → DebugLinesPass → CountReadbackPass → AtmospherePass(stub) →
//   ParticlePass(stub) → BloomPass → UIPass。
// WhiteUploadPass 仅在阴影白图上传挂起时产出 Pass(评审修复 2026-12-24:
// 与 geometry 经 white_upload_sync 瞬态缓冲建立显式 RDG 依赖)。
// Atmosphere/Particle 为渲染实现占位(后续里程碑), 注册但不产出 Pass。
// GPU 剔除/前向+聚类(B2)已按注册表接入; 多队列(C1)、渲染线程(C2)为后续
// 波次, 接口已留余地。

#include <mirfak/core/RenderSettings.hpp>
#include <mirfak/rdg/RDG.hpp>

#include <array>
#include <cstdint>
#include <string_view>

namespace pictor::mirfak {

class RenderBackend;

namespace scene { class RenderScene; }

namespace render {

struct FrameView;

/** @brief 声明期上下文: 共享资源句柄 + 每帧开关/数据。 */
struct ScenePassDeclare
{
    rdg::RDG&                 Graph;
    RenderBackend&            Backend;
    RenderSettings const&     Settings;
    FrameView const&          View;
    scene::RenderScene const& Scene;
    rdg::ResourceId           SceneColor{rdg::InvalidId};   // RGBA16F 瞬态(HDR 场景色)
    rdg::ResourceId           Depth{rdg::InvalidId};        // D32 瞬态深度
    rdg::ResourceId           Backbuffer{rdg::InvalidId};   // 导入交换链/离屏
    rdg::ResourceId           ShadowMap{rdg::InvalidId};    // D16 瞬态阴影图(仅启用时有效)
    rdg::ResourceId           BloomA{rdg::InvalidId};       // Bloom 半分辨率 ping-pong A
    rdg::ResourceId           BloomB{rdg::InvalidId};       // Bloom 半分辨率 ping-pong B
    // 每帧数据(SceneRenderGraph::Impl::Build 构建期写入, 执行回调只读):
    bool ShadowEnabled{false};
    bool BloomEnabled{false};
    std::array<float, 16> LightViewProj{};   // 阴影光 VP(1 级联)
};

/** @brief 场景帧 Pass 注册表条目(声明期)。 */
class IScenePass
{
public:
    virtual ~IScenePass() = default;

    [[nodiscard]] virtual std::string_view name() const = 0;
    virtual void declare(ScenePassDeclare& Declare) = 0;
};

} // namespace render
} // namespace pictor::mirfak
