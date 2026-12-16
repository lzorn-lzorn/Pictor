# Rhi — the Vulkan render hardware interface.
add_library(Rhi STATIC Rhi.cpp)

target_include_directories(Rhi
    PUBLIC .
    PRIVATE ${SHADER_GENERATED_DIR}
)

# 本目标自行链接自己需要的库(各自链接各自的): Vulkan 头、Infra 动态库与
# GenericPlatform 平台抽象; 依赖经 PUBLIC 传播给上层 Engine。
target_link_libraries(Rhi PUBLIC Vulkan::Headers)
target_link_libraries(Rhi PUBLIC Infra GenericPlatform)

target_compile_features(Rhi PUBLIC cxx_std_23)

# The embedded shader headers must exist before Rhi.cpp is compiled.
add_dependencies(Rhi shaders)
