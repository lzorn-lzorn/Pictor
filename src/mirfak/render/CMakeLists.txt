# MirfakRender — 帧编排(SceneRenderGraph: 几何 + 调试 + UI)
add_library(MirfakRender STATIC
    SceneRenderGraph.cpp
)
add_library(mirfak::MirfakRender ALIAS MirfakRender)
target_include_directories(MirfakRender PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(MirfakRender PUBLIC cxx_std_23)
target_link_libraries(MirfakRender PUBLIC Infra Rhi MirfakCore MirfakRDG MirfakShaders MirfakMaterial MirfakScene MirfakUI)
if(MSVC)
    target_compile_options(MirfakRender PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakRender PRIVATE -Wall -Wextra)
endif()
