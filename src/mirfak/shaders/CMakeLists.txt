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
mirfak_configure_shaders(MirfakShaders ${CMAKE_CURRENT_SOURCE_DIR}/hlsl)
if(MSVC)
    target_compile_options(MirfakShaders PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakShaders PRIVATE -Wall -Wextra)
endif()
