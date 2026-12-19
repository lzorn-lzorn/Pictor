// ============================================================================
// ShaderManifest.cpp — 内建着色器清单注册表与查找
// ============================================================================
//
// 清单数据在此手写, 与 shaders/hlsl/ 下的 HLSL 源严格一致:
//   * Params           —— uniform 参数表(名字 → 类型/偏移/大小/set/binding/阶段)
//   * LayoutEntries    —— 绑定布局条目(直接映射 rhi::BindGroupLayoutEntry)
//   * PushConstantSize —— push constant 字节数(与 render::SceneObjectPush /
//                         ui::UiPushConstants 对齐)
//
// 契约缺口说明: rhi::BindGroupLayoutEntry 无 Set 字段(头文件已冻结),
// 因此 LayoutEntries 只登记 set0 —— 材质系统(v1)只管理 set0 的实例 UBO;
// ui_rect 的 set1 合成图像采样器由 UI Pass 直接绑定(见 Material.hpp v1 范围),
// 故不在本清单的 LayoutEntries 中出现, 仅在注释中记录对应关系。

#include <mirfak/shaders/ShaderManifest.hpp>

namespace pictor::mirfak::shaders {

namespace {

// ---- 阶段可见性简写 ----
constexpr rhi::EShaderStage VertexStage = rhi::EShaderStage(rhi::EShaderStage_t::Vertex);
constexpr rhi::EShaderStage PixelStage  = rhi::EShaderStage(rhi::EShaderStage_t::Pixel);
constexpr rhi::EShaderStage VertexPixel = VertexStage | rhi::EShaderStage_t::Pixel;

// ---- scene_unlit ----
// HLSL: ConstantBuffer<SceneFrame> @ set0/binding0(vert + frag);
//       push_constant SceneObject{ float4x4 Model; float4 BaseColor; } = 80 字节(Vertex)。
// 参数偏移与 SceneFrame 的 std140 布局一致:
//   ViewProj(64) + CameraPos(16) + LightDir(16) + LightColor(16) + Ambient(16) = 128。
ShaderManifest MakeSceneUnlitManifest()
{
    ShaderManifest M;
    M.Params = {
        { "ViewProj",   EParamType::Mat4, 0,   64, 0, 0, VertexStage },
        { "CameraPos",  EParamType::Vec4, 64,  16, 0, 0, VertexPixel },
        { "LightDir",   EParamType::Vec4, 80,  16, 0, 0, PixelStage  },
        { "LightColor", EParamType::Vec4, 96,  16, 0, 0, PixelStage  },
        { "Ambient",    EParamType::Vec4, 112, 16, 0, 0, PixelStage  },
    };
    // set0/binding0: 帧级 UBO(Vertex | Pixel 可见)
    M.LayoutEntries = { { 0, rhi::EDescriptorType::UniformBuffer, 1, VertexPixel } };
    M.PushConstantSize   = 80;          // 对齐 render::SceneObjectPush
    M.PushConstantStages = VertexStage;
    return M;
}

// ---- ui_rect ----
// HLSL: ConstantBuffer<UIViewport> @ set0/binding0(vert);
//       [[vk::combinedImageSampler]] @ set1/binding0(frag, 由 UI Pass 直接绑定);
//       push_constant UiPush{ float4 Params; float4 Rect; } = 32 字节(Pixel)。
ShaderManifest MakeUIRectManifest()
{
    ShaderManifest M;
    M.Params = {
        { "Projection", EParamType::Mat4, 0, 64, 0, 0, VertexStage },
    };
    // set0/binding0: UI 视口 UBO(Vertex 可见)。
    // set1/binding0 的合成图像采样器因 rhi::BindGroupLayoutEntry 无 Set 字段而不在此登记,
    // 由 UI Pass 按 UIShaderLayout 契约直接绑定。
    M.LayoutEntries = { { 0, rhi::EDescriptorType::UniformBuffer, 1, VertexStage } };
    M.PushConstantSize   = 32;          // 对齐 ui::UiPushConstants
    M.PushConstantStages = PixelStage;
    return M;
}

// ---- blit ----
// HLSL: blit.frag 使用 [[vk::combinedImageSampler]] @ set0/binding0(采样源纹理);
//       与 fullscreen.vert(无绑定、无 push constant)配对。无 uniform 参数、无 push。
ShaderManifest MakeBlitManifest()
{
    ShaderManifest M;                   // Params 为空; PushConstantSize = 0
    M.LayoutEntries = { { 0, rhi::EDescriptorType::CombinedImageSampler, 1, PixelStage } };
    return M;
}

} // namespace

ManifestParam const* ShaderManifest::findParam(std::string_view Name) const noexcept
{
    for (ManifestParam const& Param : Params) {
        if (Param.Name == Name) {
            return &Param;
        }
    }
    return nullptr;
}

ShaderManifest const* findBuiltinManifest(std::string_view Name)
{
    // 内建清单注册表: 键为着色器名(与 ShaderSources.cpp 的内建着色器名一致)。
    // 条目为函数局部静态, 保证首次使用前完成动态初始化(含 std::vector)。
    struct Entry {
        std::string_view Name;
        ShaderManifest   Manifest;
    };
    static Entry const Entries[] = {
        { SceneUnlitShader, MakeSceneUnlitManifest() },
        { UIRectShader,     MakeUIRectManifest() },
        { BlitShader,       MakeBlitManifest() },
    };
    for (Entry const& E : Entries) {
        if (E.Name == Name) {
            return &E.Manifest;
        }
    }
    return nullptr;
}

} // namespace pictor::mirfak::shaders
