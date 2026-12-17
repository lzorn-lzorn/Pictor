# Renderer — a self-contained rendering module.
#
# 本目录只保留窗口生命周期与事件轮询(Renderer)。外部依赖全部由兄弟模块配置:
#   * SDL3::SDL3 由 infra/platform 配置(见其 CMakeLists), 本模块直接复用;
#   * Rhi(渲染后端子目标)由 infra/rhi 配置, Vulkan 头与其嵌入的 SPIR-V 头
#     经 Rhi 的 PUBLIC 链接传播到本模块, 无需在此重复配置。

add_library(Renderer STATIC Renderer.cpp)

target_include_directories(Renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# 本模块自行链接自己需要的库(各自链接各自的, 不依赖上层 engine/CMakeLists.txt
# 代链接): Infra 是唯一的跨模块依赖(动态库), Rhi 是本模块的渲染后端子目标;
# SDL3 目标由 infra/platform 创建, Vulkan 头经 Rhi 的 PUBLIC 链接流入。
target_link_libraries(Renderer PUBLIC Infra Rhi SDL3::SDL3)

target_compile_features(Renderer PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Renderer PRIVATE /W4 /utf-8)
else()
    target_compile_options(Renderer PRIVATE -Wall -Wextra)
endif()
