# Rhi — the Vulkan render hardware interface.
#
# 接口声明在 Rhi.hpp; Vulkan 后端实现在 backends/vulkan/.
# 组织(升级计划 Phase 1~5): 所有权根 Context / 特性协商 Features / 同步 Sync /
# 内存页式分配 MemoryAllocator + TransientHeap / 描述符 arena DescriptorAllocator /
# 绑定组 BindGroup / 管线 Pipeline / 命令列表 CommandList / 交换链 Swapchain。
add_library(Rhi STATIC
    Rhi.cpp
    RhiSystem.cpp
    backends/vulkan/VulkanContext.cpp
    backends/vulkan/VulkanFeatures.cpp
    backends/vulkan/VulkanRHI.cpp
    backends/vulkan/VulkanDevice.cpp
    backends/vulkan/VulkanMemoryAllocator.cpp
    backends/vulkan/VulkanTransientHeap.cpp
    backends/vulkan/VulkanDescriptorAllocator.cpp
    backends/vulkan/VulkanBindGroup.cpp
    backends/vulkan/VulkanPipeline.cpp
    backends/vulkan/VulkanCommandList.cpp
    backends/vulkan/VulkanSync.cpp
    backends/vulkan/VulkanSwapchain.cpp
)

target_include_directories(Rhi
    PUBLIC .
    PUBLIC ${SHADER_GENERATED_DIR}
)

# Windows 上以 HWND 创建 surface(VK_KHR_win32_surface)
if(WIN32)
    target_compile_definitions(Rhi PUBLIC VK_USE_PLATFORM_WIN32_KHR)
endif()

# 本目标自行链接自己需要的库(各自链接各自的): Vulkan 头、Infra 动态库与
# GenericPlatform 平台抽象; 依赖经 PUBLIC 传播给上层 Engine。
target_link_libraries(Rhi PUBLIC Vulkan::Headers)
target_link_libraries(Rhi PUBLIC Infra GenericPlatform)

target_compile_features(Rhi PUBLIC cxx_std_23)

# The embedded shader headers must exist before the RHI sources are compiled.
add_dependencies(Rhi shaders)
