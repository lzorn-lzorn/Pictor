# Engine — 平台 / 渲染 / 引擎外壳 + 初始化编排
#
# 模块内部结构:
#   platform/     平台抽象接口(header-only)
#   renderer/     SDL3 窗口 + Vulkan 渲染(SDL3 vendored、Vulkan 头、DXC、HLSL→SPIR-V
#                 均在 renderer/CMakeLists.txt 内部完成)
#   rhi/          Vulkan 渲染硬件接口(嵌入 renderer 生成的 SPIR-V 头)
#   initializer/  初始化编排器(Initializer)与子系统接口(EngineSubsystem)
#
# 构建模式(本文件只做【整合】, 不直接链接任何外部库):
#   * 每个内部目标在自己目录的 CMakeLists 中链接自己需要的库, 各自链接各自的:
#       renderer/CMakeLists.txt → Infra(动态库) + Rhi + SDL3::SDL3
#       rhi/CMakeLists.txt      → Infra(动态库) + Vulkan::Headers + GenericPlatform
#       platform/CMakeLists.txt → 无依赖(纯接口)
#     各模块对 Infra 的 PUBLIC 链接随下方整合传播给最终消费者;
#   * Engine 作为 engine 整体的静态库, 只在本文件合并内部模块目标, 不再
#     在此处链接 Infra 等库 —— Engine 自身对 Infra 的编译/链接要求经
#     Renderer / Rhi 的 PUBLIC 链接传递。
#
# SDL3 (vendored under external/SDL) 在 add_subdirectory 之前配置:
# platform/(GenericWindow) 与 renderer/ 都直接依赖 SDL3, 而 SDL3::SDL3
# 目标必须先于两者的 target_link_libraries 存在。
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_SOURCE_DIR}/external/SDL "${CMAKE_BINARY_DIR}/external/SDL"
                 EXCLUDE_FROM_ALL)

add_subdirectory(platform)
add_subdirectory(renderer)
add_subdirectory(rhi)

add_library(Engine STATIC
    Engine.cpp
    initializer/Initializer.cpp
)

target_include_directories(Engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# 整合内部模块目标(依赖已在各自 CMakeLists 中接好); Infra 动态库经
# Renderer / Rhi 的 PUBLIC 链接流入最终链接行。
target_link_libraries(Engine PUBLIC Renderer Rhi GenericPlatform)
target_compile_features(Engine PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Engine PRIVATE /W4 /utf-8)
else()
    target_compile_options(Engine PRIVATE -Wall -Wextra)
endif()
