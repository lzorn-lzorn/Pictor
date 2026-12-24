// ============================================================================
// ShaderSources.cpp — 内建着色器 SPIR-V 嵌入字节登记表
// ============================================================================
//
// HLSL 经 DXC 编译为 SPIR-V, 由 cmake/MirfakShaders.cmake 生成 C 头嵌入
// (格式: alignas(4) static const unsigned char <名>[] = {...}; 无 size 变量,
// 长度用 sizeof(数组) 取得)。本文件只负责字节登记, 不做任何设备操作;
// 清单数据(参数模式/绑定布局)见 ShaderManifest.cpp, 模块缓存见 ShaderLibrary.cpp。
//
// 注意: BuiltinShader 头文件(已冻结)不含 ContentHash 字段, 内容哈希
// (FNV-1a 64) 由 ShaderLibrary::get() 在创建模块时对嵌入字节现算。

#include <mirfak/shaders/ShaderLibrary.hpp>
#include <mirfak/shaders/ShaderManifest.hpp>   // SceneUnlitShader / UIRectShader / BlitShader 名称常量

#include <cstddef>
#include <span>

// 构建期生成头(build-engine/src/mirfak/shaders/generated/shaders 在 include path)。
#include "scene_unlit_vert_spv.h"
#include "scene_unlit_frag_spv.h"
#include "scene_line_vert_spv.h"
#include "scene_line_frag_spv.h"
#include "scene_depth_vert_spv.h"
#include "sponza_vert_spv.h"
#include "sponza_frag_spv.h"
#include "rain_vert_spv.h"
#include "rain_frag_spv.h"
#include "ui_rect_vert_spv.h"
#include "ui_rect_frag_spv.h"
#include "fullscreen_vert_spv.h"
#include "blit_frag_spv.h"
#include "bloom_bright_frag_spv.h"
#include "bloom_blur_frag_spv.h"
#include "bloom_composite_frag_spv.h"
#include "cull_comp_spv.h"
#include "cluster_comp_spv.h"
#include "brdf_lut_comp_spv.h"
#include "env_cubemap_comp_spv.h"
#include "ssao_comp_spv.h"
#include "ssao_blur_comp_spv.h"
#include "taa_comp_spv.h"
#include "ssr_comp_spv.h"

namespace pictor::mirfak::shaders {

namespace {

// 把生成头里的 unsigned char 数组包装成只读字节 span。
template <size_t N>
std::span<std::byte const> SpvSpan(unsigned char const (&Bytes)[N]) noexcept
{
    return { reinterpret_cast<std::byte const*>(Bytes), N };
}

// 内建着色器登记表: { 名称, 阶段, 嵌入字节 }。
// "blit" 与 bloom_* 管线的顶点阶段复用 fullscreen.vert, 片元阶段各用自身。
BuiltinShader const GBuiltinShaders[] = {
    { SceneUnlitShader,     rhi::EShaderStage_t::Vertex, SpvSpan(scene_unlit_vert_spv) },
    { SceneUnlitShader,     rhi::EShaderStage_t::Pixel,  SpvSpan(scene_unlit_frag_spv) },
    { SceneLineShader,      rhi::EShaderStage_t::Vertex, SpvSpan(scene_line_vert_spv) },
    { SceneLineShader,      rhi::EShaderStage_t::Pixel,  SpvSpan(scene_line_frag_spv) },
    { SceneDepthShader,     rhi::EShaderStage_t::Vertex, SpvSpan(scene_depth_vert_spv) },
    { SponzaShader,         rhi::EShaderStage_t::Vertex, SpvSpan(sponza_vert_spv) },
    { SponzaShader,         rhi::EShaderStage_t::Pixel,  SpvSpan(sponza_frag_spv) },
    { RainShader,           rhi::EShaderStage_t::Vertex, SpvSpan(rain_vert_spv) },
    { RainShader,           rhi::EShaderStage_t::Pixel,  SpvSpan(rain_frag_spv) },
    { UIRectShader,         rhi::EShaderStage_t::Vertex, SpvSpan(ui_rect_vert_spv) },
    { UIRectShader,         rhi::EShaderStage_t::Pixel,  SpvSpan(ui_rect_frag_spv) },
    { BlitShader,           rhi::EShaderStage_t::Vertex, SpvSpan(fullscreen_vert_spv) },
    { BlitShader,           rhi::EShaderStage_t::Pixel,  SpvSpan(blit_frag_spv) },
    { BloomBrightShader,    rhi::EShaderStage_t::Vertex, SpvSpan(fullscreen_vert_spv) },
    { BloomBrightShader,    rhi::EShaderStage_t::Pixel,  SpvSpan(bloom_bright_frag_spv) },
    { BloomBlurShader,      rhi::EShaderStage_t::Vertex, SpvSpan(fullscreen_vert_spv) },
    { BloomBlurShader,      rhi::EShaderStage_t::Pixel,  SpvSpan(bloom_blur_frag_spv) },
    { BloomCompositeShader, rhi::EShaderStage_t::Vertex, SpvSpan(fullscreen_vert_spv) },
    { BloomCompositeShader, rhi::EShaderStage_t::Pixel,  SpvSpan(bloom_composite_frag_spv) },
    { CullShader,           rhi::EShaderStage_t::Compute, SpvSpan(cull_comp_spv) },
    { ClusterShader,        rhi::EShaderStage_t::Compute, SpvSpan(cluster_comp_spv) },
    { BrdfLutShader,        rhi::EShaderStage_t::Compute, SpvSpan(brdf_lut_comp_spv) },
    { EnvCubemapShader,     rhi::EShaderStage_t::Compute, SpvSpan(env_cubemap_comp_spv) },
    { SsaoShader,           rhi::EShaderStage_t::Compute, SpvSpan(ssao_comp_spv) },
    { SsaoBlurShader,       rhi::EShaderStage_t::Compute, SpvSpan(ssao_blur_comp_spv) },
    { TaaShader,            rhi::EShaderStage_t::Compute, SpvSpan(taa_comp_spv) },
    { SsrShader,            rhi::EShaderStage_t::Compute, SpvSpan(ssr_comp_spv) },
};

} // namespace

std::span<BuiltinShader const> ShaderLibrary::builtinShaders()
{
    return GBuiltinShaders;
}

} // namespace pictor::mirfak::shaders
