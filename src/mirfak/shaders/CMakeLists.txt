# MirfakShaders — 内建着色器清单 / 模块缓存 / HLSL 编译嵌入
add_library(MirfakShaders STATIC
    ShaderManifest.cpp
    ShaderLibrary.cpp
    ShaderSources.cpp
)
add_library(mirfak::MirfakShaders ALIAS MirfakShaders)
target_include_directories(MirfakShaders PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakShaders PUBLIC cxx_std_23)
target_link_libraries(MirfakShaders PUBLIC Infra Rhi)

# ---------------------------------------------------------------------------
# 构建期 SPIR-V 反射工具(P2): 解析 .spv 生成 ShaderManifest.generated.inc。
# 独立可执行, 纯标准库 —— 运行时库 mirfak 不链接它, 也不依赖 DXC。
# 须在 mirfak_configure_shaders 调用之前定义(经 REFLECT_TARGET 传入)。
# ---------------------------------------------------------------------------
add_executable(MirfakShaderReflect tools/ShaderReflect.cpp)
target_compile_features(MirfakShaderReflect PRIVATE cxx_std_23)
if(MSVC)
    target_compile_options(MirfakShaderReflect PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakShaderReflect PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# 着色器清单分组规格(P2 反射输入): "注册表键:名字.阶段[,名字.阶段...]"。
# 键与 ShaderSources.cpp 的内建登记名一致; blit 与 bloom_* 的顶点阶段复用
# fullscreen.vert(生成清单时按阶段合并)。
# ---------------------------------------------------------------------------
set(MirfakShaderManifests
    "scene_unlit:scene_unlit.vert,scene_unlit.frag"
    "scene_line:scene_line.vert,scene_line.frag"
    "scene_depth:scene_depth.vert"
    "sponza:sponza.vert,sponza.frag"
    "rain:rain.vert,rain.frag"
    "ui_rect:ui_rect.vert,ui_rect.frag"
    "blit:fullscreen.vert,blit.frag"
    "bloom_bright:fullscreen.vert,bloom_bright.frag"
    "bloom_blur:fullscreen.vert,bloom_blur.frag"
    "bloom_composite:fullscreen.vert,bloom_composite.frag"
    "cull:cull.comp"
    "cluster:cluster.comp"
    "brdf_lut:brdf_lut.comp"
    "env_cubemap:env_cubemap.comp"
    "ssao:ssao.comp"
    "ssao_blur:ssao_blur.comp"
    "taa:taa.comp"
    "ssr:ssr.comp")

mirfak_configure_shaders(MirfakShaders ${CMAKE_CURRENT_SOURCE_DIR}/hlsl
    REFLECT_TARGET MirfakShaderReflect
    MANIFESTS "${MirfakShaderManifests}")

if(MSVC)
    target_compile_options(MirfakShaders PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakShaders PRIVATE -Wall -Wextra)
endif()
