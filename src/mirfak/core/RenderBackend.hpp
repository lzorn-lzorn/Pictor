#pragma once
#include <infra/common/Export.hpp>
// ============================================================================
// RenderBackend.hpp — 设备侧渲染后端(设备缓存集)
// ============================================================================
//
// RenderBackend 聚合渲染器在"某台设备"上的全部缓存子系统:
//   Uploads    帧槽位 staging 上传
//   Shaders    着色器模块缓存(内建清单)
//   Materials  材质模板/实例库
//   Binder     材质绑定(UBO 打包 + bind group)
//   Meshes     GPU 网格注册表(资产上传)
//   UI         UI 渲染器(顶点缓冲/白图/管线)
//
// 实时路径(RenderService)在 RhiSystem 设备上持有一份; 离线路径
// (OfflineSession)在 headless 设备上持有另一份 —— 渲染管线代码
// (SceneRenderGraph)只依赖本聚合, 不感知设备来源。

#include <infra/rhi/Rhi.hpp>

#include <cstdint>
#include <memory>

namespace pictor::mirfak {

class UploadManager;
class TextureRegistry;

namespace shaders { class ShaderLibrary; }
namespace material { class MaterialLibrary; class MaterialBinder; }
namespace scene { class MeshRegistry; }
namespace ui { class UIRenderer; }

class PICTOR_CORE_API RenderBackend
{
public:
    explicit RenderBackend(rhi::RDevice& Device, uint32_t FrameSlots = 2);
    ~RenderBackend();

    RenderBackend(RenderBackend const&) = delete;
    RenderBackend& operator=(RenderBackend const&) = delete;

    [[nodiscard]] rhi::RDevice& device() const noexcept { return *Device; }

    UploadManager& uploads();
    TextureRegistry& textures();   // 场景纹理(材质贴图; 与 UI 纹理通道同契约)
    shaders::ShaderLibrary& shaders();
    material::MaterialLibrary& materials();
    material::MaterialBinder& binder();
    scene::MeshRegistry& meshes();
    ui::UIRenderer& ui();

    /** @brief 设备失效时清空全部 GPU 侧缓存(资产 CPU 副本保留)。 */
    void invalidateDeviceResources() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Impl;
    rhi::RDevice* Device{nullptr};
};

} // namespace pictor::mirfak
