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
#include "ui_rect_vert_spv.h"
#include "ui_rect_frag_spv.h"
#include "fullscreen_vert_spv.h"
#include "blit_frag_spv.h"

namespace pictor::mirfak::shaders {

namespace {

// 把生成头里的 unsigned char 数组包装成只读字节 span。
template <size_t N>
std::span<std::byte const> SpvSpan(unsigned char const (&Bytes)[N]) noexcept
{
    return { reinterpret_cast<std::byte const*>(Bytes), N };
}

// 内建着色器登记表: { 名称, 阶段, 嵌入字节 }。
// "blit" 管线的顶点阶段复用 fullscreen.vert, 片元阶段为 blit.frag。
BuiltinShader const GBuiltinShaders[] = {
    { SceneUnlitShader, rhi::EShaderStage_t::Vertex, SpvSpan(scene_unlit_vert_spv) },
    { SceneUnlitShader, rhi::EShaderStage_t::Pixel,  SpvSpan(scene_unlit_frag_spv) },
    { UIRectShader,     rhi::EShaderStage_t::Vertex, SpvSpan(ui_rect_vert_spv) },
    { UIRectShader,     rhi::EShaderStage_t::Pixel,  SpvSpan(ui_rect_frag_spv) },
    { BlitShader,       rhi::EShaderStage_t::Vertex, SpvSpan(fullscreen_vert_spv) },
    { BlitShader,       rhi::EShaderStage_t::Pixel,  SpvSpan(blit_frag_spv) },
};

} // namespace

std::span<BuiltinShader const> ShaderLibrary::builtinShaders()
{
    return GBuiltinShaders;
}

} // namespace pictor::mirfak::shaders
