// RenderBackend.cpp — 设备侧渲染后端(设备缓存集)实现
// ============================================================================
//
// 按序聚合一台设备上的全部缓存子系统:
//   Uploads   帧槽位 staging 上传(设备经构造注入, 见 UploadManager.hpp)
//   Shaders   着色器模块缓存(内建清单)
//   Materials 材质模板/实例库(纯 CPU, 设备无关)
//   Binder    材质绑定(UBO 打包 + bind group)
//   Meshes    GPU 网格注册表(资产上传)
//   UI        UI 渲染器(顶点缓冲/白图/管线)
//
// 实时路径(RenderService)在 RhiSystem 设备上持有一份; 离线路径
// (OfflineSession)在 headless 设备上持有另一份。

#include <mirfak/core/RenderBackend.hpp>

#include <mirfak/core/TextureRegistry.hpp>
#include <mirfak/core/UploadManager.hpp>
#include <mirfak/material/Material.hpp>
#include <mirfak/material/MaterialBinder.hpp>
#include <mirfak/scene/MeshRegistry.hpp>
#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/ui/UIRenderer.hpp>

#include <infra/logger/Logger.hpp>

#include <utility>

namespace pictor::mirfak {

DECLARE_LOG_CATEGORY(LogRenderBackend, "#2980B9");

struct RenderBackend::Impl
{
    UploadManager              Uploads;
    TextureRegistry            Textures;
    shaders::ShaderLibrary     Shaders;
    material::MaterialLibrary  Materials;
    material::MaterialBinder   Binder;
    scene::MeshRegistry        Meshes;
    ui::UIRenderer             Ui;

    Impl(rhi::RDevice& Device, uint32_t FrameSlots)
        : Uploads(Device, FrameSlots)
        , Textures(Device, FrameSlots)
        , Binder(Device)
        , Meshes(Device)
        , Ui(Device, FrameSlots)   // UI 几何/UBO/上传按同槽位数 ring(P0-3)
    {
    }
};

RenderBackend::RenderBackend(rhi::RDevice& InDevice, uint32_t FrameSlots)
    // 注: 成员 Impl 与嵌套类型 Impl 同名, X::Impl 在类作用域内解析为数据成员;
    // 经 decltype(成员)::element_type 取嵌套类型(头文件契约冻结, 无法改名)。
    : Impl(std::make_unique<decltype(Impl)::element_type>(InDevice, FrameSlots))
    , Device(&InDevice)
{
}

RenderBackend::~RenderBackend() = default;

UploadManager& RenderBackend::uploads()
{
    return Impl->Uploads;
}

TextureRegistry& RenderBackend::textures()
{
    return Impl->Textures;
}

shaders::ShaderLibrary& RenderBackend::shaders()
{
    return Impl->Shaders;
}

material::MaterialLibrary& RenderBackend::materials()
{
    return Impl->Materials;
}

material::MaterialBinder& RenderBackend::binder()
{
    return Impl->Binder;
}

scene::MeshRegistry& RenderBackend::meshes()
{
    return Impl->Meshes;
}

ui::UIRenderer& RenderBackend::ui()
{
    return Impl->Ui;
}

void RenderBackend::invalidateDeviceResources() noexcept
{
    // 设备失效: 依次清空各子系统的 GPU 侧缓存(CPU 副本保留)。
    Impl->Shaders.invalidateDeviceResources();
    Impl->Binder.invalidateDeviceResources();
    Impl->Meshes.invalidateDeviceResources();
    Impl->Textures.invalidateDeviceResources();
    Impl->Ui.invalidateDeviceResources();
    // Uploads: staging 缓冲为帧内对象, 槽位 fence 语义负责其生命周期,
    // 设备失效时随下一轮 stage 按需重建, 无需在此清空。
}

} // namespace pictor::mirfak
