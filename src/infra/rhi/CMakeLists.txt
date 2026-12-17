# Rhi — the Vulkan render hardware interface.
#
# 接口声明在 Rhi.hpp; Vulkan 后端实现在 backends/vulkan/.
# 组织(升级计划 Phase 1~5): 所有权根 Context / 特性协商 Features / 同步 Sync /
# 内存页式分配 MemoryAllocator + TransientHeap / 描述符 arena DescriptorAllocator /
# 绑定组 BindGroup / 管线 Pipeline / 命令列表 CommandList / 交换链 Swapchain。
#
# 本目录自包含: Vulkan 头(FetchContent)、DXC 与 HLSL→SPIR-V 着色器编译全部在
# 本文件内部完成; 生成的 SPIR-V 头被 Rhi 嵌入, 并随 Rhi 的 PUBLIC 头路径暴露给
# 上层(Pictor 入口直接 #include <triangle_*_spv.h>).

include(FetchContent)

# ---------------------------------------------------------------------------
# Vulkan — headers (vulkan.h / vulkan.hpp / vulkan_raii.hpp), pinned tag.
#
# No Vulkan SDK is required: vk::raii loads the runtime loader (vulkan-1.dll,
# shipped by the GPU driver) dynamically, so we only need the headers here.
# ---------------------------------------------------------------------------
set(VULKAN_HEADERS_TAG "vulkan-sdk-1.4.350.0")

FetchContent_Declare(Vulkan-Headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG        ${VULKAN_HEADERS_TAG}
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Vulkan-Headers)

# ---------------------------------------------------------------------------
# DXC (DirectX Shader Compiler) — compiles HLSL to SPIR-V.
#
# Resolution order:
#   1. -DDXC_EXECUTABLE=/path/to/dxc (explicit override).
#   2. On non-Windows hosts a native `dxc` already on PATH (e.g. installed via
#      Homebrew); the Windows .exe below cannot run under macOS/Linux.
#   3. On Windows a pinned prebuilt package (dxc.exe + dxcompiler.dll) is
#      downloaded and extracted once at configure time; the hash pins the exact
#      artifact.
# ---------------------------------------------------------------------------
set(DXC_EXECUTABLE "" CACHE FILEPATH "Path to dxc (empty = auto-detect/download)")

if(NOT DXC_EXECUTABLE AND NOT WIN32)
    find_program(_PICTOR_DXC NAMES dxc)
    if(NOT _PICTOR_DXC)
        message(FATAL_ERROR
            "No native `dxc` found on PATH. Install DirectX Shader Compiler "
            "(`brew install directx-shader-compiler`) or pass "
            "-DDXC_EXECUTABLE=/path/to/dxc.")
    endif()
    set(DXC_EXECUTABLE "${_PICTOR_DXC}")
endif()

if(NOT DXC_EXECUTABLE)
    set(DXC_VERSION "v1.9.2609")
    set(DXC_URL "https://github.com/microsoft/DirectXShaderCompiler/releases/download/${DXC_VERSION}/dxc_2026_09_29.zip")
    set(DXC_SHA256 "ad31b1fc8443175d204f77a611fdb3ef2ec42759bdc2f1167368de24a4a7e7f1")

    set(DXC_EXTRACT_DIR "${CMAKE_BINARY_DIR}/_dxc")
    if(NOT EXISTS "${DXC_EXTRACT_DIR}")
        file(DOWNLOAD "${DXC_URL}" "${CMAKE_BINARY_DIR}/dxc.zip"
             EXPECTED_HASH "SHA256=${DXC_SHA256}"
             STATUS download_status)
        list(GET download_status 0 download_code)
        if(NOT download_code EQUAL 0)
            message(FATAL_ERROR "Failed to download DXC from ${DXC_URL}: ${download_status}")
        endif()
        file(MAKE_DIRECTORY "${DXC_EXTRACT_DIR}")
        file(ARCHIVE_EXTRACT INPUT "${CMAKE_BINARY_DIR}/dxc.zip" DESTINATION "${DXC_EXTRACT_DIR}")
    endif()

    # The package ships bin/{arm64,x64,x86}/dxc.exe; pick the host architecture.
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_dxc_arch "x64")
    else()
        set(_dxc_arch "x86")
    endif()
    set(DXC_EXECUTABLE "${DXC_EXTRACT_DIR}/bin/${_dxc_arch}/dxc.exe")
    if(NOT EXISTS "${DXC_EXECUTABLE}")
        file(GLOB_RECURSE DXC_EXE_CANDIDATES "${DXC_EXTRACT_DIR}/dxc.exe")
        if(NOT DXC_EXE_CANDIDATES)
            message(FATAL_ERROR "dxc.exe not found in the downloaded DXC package.")
        endif()
        list(GET DXC_EXE_CANDIDATES 0 DXC_EXECUTABLE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Shaders: compile HLSL -> SPIR-V -> embed as C++ headers
# ---------------------------------------------------------------------------
set(SHADER_SOURCE_DIR ${CMAKE_SOURCE_DIR}/shaders)
set(SHADER_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/shaders)
file(MAKE_DIRECTORY ${SHADER_GENERATED_DIR})

set(SHADER_FILES
    triangle.vert.hlsl
    triangle.frag.hlsl
)

set(GENERATED_SHADER_HEADERS "")

foreach(shader IN LISTS SHADER_FILES)
    # "triangle.vert.hlsl" -> "triangle.vert" -> "triangle_vert"
    string(REPLACE ".hlsl" "" shader_stem "${shader}")
    string(REPLACE "." "_" shader_var "${shader_stem}")

    # Choose the DXC target profile from the shader stage.
    if(shader MATCHES "vert")
        set(dxc_profile "vs_6_0")
    elseif(shader MATCHES "frag")
        set(dxc_profile "ps_6_0")
    else()
        message(FATAL_ERROR "Cannot infer shader stage from '${shader}'.")
    endif()

    set(spv    ${SHADER_GENERATED_DIR}/${shader_var}.spv)
    set(header ${SHADER_GENERATED_DIR}/${shader_var}_spv.h)

    add_custom_command(
        OUTPUT ${spv}
        COMMAND ${DXC_EXECUTABLE} -spirv -T ${dxc_profile} -E main -Fo ${spv}
                ${SHADER_SOURCE_DIR}/${shader}
        DEPENDS ${SHADER_SOURCE_DIR}/${shader}
        COMMENT "Compiling ${shader} to SPIR-V (DXC, ${dxc_profile})"
        VERBATIM
    )

    add_custom_command(
        OUTPUT ${header}
        COMMAND ${CMAKE_COMMAND}
                -DINPUT=${spv}
                -DOUTPUT=${header}
                -DNAME=${shader_var}_spv
                -P ${CMAKE_SOURCE_DIR}/cmake/spv_to_header.cmake
        DEPENDS ${spv} ${CMAKE_SOURCE_DIR}/cmake/spv_to_header.cmake
        COMMENT "Embedding ${shader} SPIR-V into ${shader_var}_spv.h"
        VERBATIM
    )

    list(APPEND GENERATED_SHADER_HEADERS ${header})
endforeach()

add_custom_target(shaders ALL DEPENDS ${GENERATED_SHADER_HEADERS})

# ---------------------------------------------------------------------------
# Target
# ---------------------------------------------------------------------------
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

# macOS 上以 CAMetalLayer 创建 surface(VK_EXT_metal_surface); Metal 表面属于
# beta 扩展, 包装器与创建函数都要求 VK_ENABLE_BETA_EXTENSIONS 才会展开.
if(APPLE)
    target_compile_definitions(Rhi PUBLIC VK_USE_PLATFORM_METAL_EXT VK_ENABLE_BETA_EXTENSIONS)
endif()

# 本目标自行链接自己需要的库(各自链接各自的): Vulkan 头、Infra 与
# GenericPlatform 平台抽象; 依赖经 PUBLIC 传播给上层 Engine。
target_link_libraries(Rhi PUBLIC Vulkan::Headers)
target_link_libraries(Rhi PUBLIC Infra GenericPlatform)

target_compile_features(Rhi PUBLIC cxx_std_23)

# The embedded shader headers must exist before the RHI sources are compiled.
add_dependencies(Rhi shaders)
