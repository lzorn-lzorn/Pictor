# =============================================================================
# MirfakShaders.cmake — mirfak 着色器编译: HLSL → SPIR-V → C++ 头嵌入
# =============================================================================
#
# 与 infra/rhi 的着色器链同源(spv_to_header.cmake 复用), 抽成独立函数供
# mirfak 各渲染子库使用。DXC 解析顺序:
#   1. 复用 -DDXC_EXECUTABLE(infra/rhi 已解析并缓存);
#   2. 非 Windows 宿主从 PATH 查找 dxc(brew install directx-shader-compiler);
#   3. 失败则配置期报错(着色器是 mirfak 渲染路径的硬依赖)。
#
# 阶段推断: .vert → vs_6_0, .frag → ps_6_0, .comp → cs_6_0(其他报错)。
# 产物: <stem>_spv.h(标识符 <stem>_spv), 约定与 infra 一致。

function(mirfak_configure_shaders Target ShaderSourceDir)
    if(NOT DXC_EXECUTABLE)
        if(WIN32)
            message(FATAL_ERROR "mirfak: 未提供 DXC_EXECUTABLE, 且 Windows 自动下载由 infra/rhi 负责(先配置 infra)")
        endif()
        find_program(_MIRFAK_DXC NAMES dxc)
        if(NOT _MIRFAK_DXC)
            message(FATAL_ERROR
                "mirfak: 未找到 dxc。安装 DirectX Shader Compiler "
                "(brew install directx-shader-compiler) 或传 -DDXC_EXECUTABLE=/path/to/dxc。")
        endif()
        set(DXC_EXECUTABLE "${_MIRFAK_DXC}" CACHE FILEPATH "Path to dxc" FORCE)
    endif()

    set(_mirfak_generated_dir ${CMAKE_CURRENT_BINARY_DIR}/generated/shaders)
    file(MAKE_DIRECTORY ${_mirfak_generated_dir})
    file(GLOB _mirfak_hlsl "${ShaderSourceDir}/*.hlsl")
    if(NOT _mirfak_hlsl)
        message(FATAL_ERROR "mirfak: 着色器目录无 .hlsl 源: ${ShaderSourceDir}")
    endif()

    set(_mirfak_headers "")
    foreach(_shader IN LISTS _mirfak_hlsl)
        # CMake ≥3.14 的 NAME_WE 剥最长扩展名("a.vert.hlsl"→"a"), 这里显式解析:
        # "scene_unlit.vert.hlsl" → "scene_unlit.vert" → 变量 "scene_unlit_vert"
        get_filename_component(_file "${_shader}" NAME)
        string(REGEX REPLACE "\\.hlsl$" "" _stem "${_file}")
        string(REPLACE "." "_" _var "${_stem}")

        if(_file MATCHES "\\.vert\\.hlsl$")
            set(_profile "vs_6_0")
        elseif(_file MATCHES "\\.frag\\.hlsl$")
            set(_profile "ps_6_0")
        elseif(_file MATCHES "\\.comp\\.hlsl$")
            set(_profile "cs_6_0")
        else()
            message(FATAL_ERROR "mirfak: 无法从扩展名推断着色器阶段: ${_shader}")
        endif()

        set(_spv    ${_mirfak_generated_dir}/${_var}.spv)
        set(_header ${_mirfak_generated_dir}/${_var}_spv.h)

        add_custom_command(
            OUTPUT ${_spv}
            COMMAND ${DXC_EXECUTABLE} -spirv -T ${_profile} -E main -Fo ${_spv}
                    ${_shader}
            DEPENDS ${_shader}
            COMMENT "Compiling ${_name} to SPIR-V (DXC, ${_profile})"
            VERBATIM
        )
        add_custom_command(
            OUTPUT ${_header}
            COMMAND ${CMAKE_COMMAND}
                    -DINPUT=${_spv}
                    -DOUTPUT=${_header}
                    -DNAME=${_var}_spv
                    -P ${CMAKE_SOURCE_DIR}/cmake/spv_to_header.cmake
            DEPENDS ${_spv} ${CMAKE_SOURCE_DIR}/cmake/spv_to_header.cmake
            COMMENT "Embedding ${_var} SPIR-V into ${_var}_spv.h"
            VERBATIM
        )
        list(APPEND _mirfak_headers ${_header})
    endforeach()

    # 编译产物先于目标源编译; 头路径暴露给目标内部源
    target_sources(${Target} PRIVATE ${_mirfak_headers})
    target_include_directories(${Target} PRIVATE ${_mirfak_generated_dir})
endfunction()
