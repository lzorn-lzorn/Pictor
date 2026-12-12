# Engine — 平台 / 渲染 / 引擎外壳 + 初始化编排
#
# 模块内部结构:
#   platform/     平台抽象接口(header-only)
#   renderer/     SDL3 窗口 + Vulkan 渲染(SDL3 vendored、Vulkan 头、DXC、HLSL→SPIR-V
#                 均在 renderer/CMakeLists.txt 内部完成)
#   rhi/          Vulkan 渲染硬件接口(嵌入 renderer 生成的 SPIR-V 头)
#   initializer/  初始化编排器(Initializer)与子系统接口(EngineSubsystem)
#
# 模块级目标 Engine 由 Engine.cpp + initializer/Initializer.cpp 组成,
# 对外暴露 src/ 作为 include 根, 使 <engine/...> / <infra/...> 前缀可用.
add_subdirectory(platform)
add_subdirectory(renderer)
add_subdirectory(rhi)

add_library(Engine STATIC
    Engine.cpp
    initializer/Initializer.cpp
)

target_include_directories(Engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# Engine 依赖: Infra(任务/内存/容器/事件) + Renderer(窗口/Vulkan) + GenericPlatform.
target_link_libraries(Engine PUBLIC Infra Renderer GenericPlatform)
target_compile_features(Engine PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Engine PRIVATE /W4 /utf-8)
else()
    target_compile_options(Engine PRIVATE -Wall -Wextra)
endif()
