# =============================================================================
# Mirfak — 引擎级渲染框架(仅依赖 infra: Infra / Rhi / GenericPlatform)
# =============================================================================
#
# 模块边界(设计提案第 0 节):
#   * 全部子库的 PUBLIC 依赖只允许 infra 目标; 禁 Engine / Caelum / Game / SDL;
#   * 着色器经 cmake/MirfakShaders.cmake 编译(DXC → SPIR-V → 头嵌入);
#   * 与 caelum 的对接放可选子模块(后续里程碑), 不进入本聚合。

include(${CMAKE_SOURCE_DIR}/cmake/MirfakShaders.cmake)

add_subdirectory(core)
add_subdirectory(rdg)
add_subdirectory(shaders)
add_subdirectory(material)
add_subdirectory(scene)
add_subdirectory(render)
add_subdirectory(ui)
add_subdirectory(offline)

add_library(Mirfak INTERFACE)
add_library(mirfak::Mirfak ALIAS Mirfak)
target_link_libraries(Mirfak INTERFACE
    MirfakCore MirfakRDG MirfakShaders MirfakMaterial MirfakScene MirfakRender MirfakUI MirfakOffline)
target_include_directories(Mirfak INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(Mirfak INTERFACE cxx_std_23)

# MirfakOfflineDemo — 离线渲染演示/端到端冒烟(headless → PPM)
add_executable(MirfakOfflineDemo tools/OfflineDemo.cpp)
target_link_libraries(MirfakOfflineDemo PRIVATE Mirfak)
target_include_directories(MirfakOfflineDemo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(MirfakOfflineDemo PRIVATE cxx_std_23)
if(MSVC)
    target_compile_options(MirfakOfflineDemo PRIVATE /W4 /utf-8)
else()
    target_compile_options(MirfakOfflineDemo PRIVATE -Wall -Wextra)
endif()
