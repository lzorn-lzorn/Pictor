# Engine — 引擎外壳 + 初始化编排器(Initializer)
add_library(Engine STATIC
    Engine.cpp
    Initializer.cpp
)

# 暴露 src/ 作为 include 根, 使 <runtime/...> / <infra/...> 前缀可用.
target_include_directories(Engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)

# Engine 依赖: Infra(任务/内存/容器/事件) + Renderer(窗口/Vulkan) + GenericPlatform.
target_link_libraries(Engine PUBLIC Infra Renderer GenericPlatform)
target_compile_features(Engine PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(Engine PRIVATE /W4 /utf-8)
else()
    target_compile_options(Engine PRIVATE -Wall -Wextra)
endif()
