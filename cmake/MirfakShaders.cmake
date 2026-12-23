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
#
# P2 扩展(反射 + 热重载):
#   * REFLECT_TARGET: 构建期 SPIR-V 反射工具(MirfakShaderReflect), 在全部
#     .spv 生成之后运行, 输出 ShaderManifest.generated.inc(写入本函数的
#     generated 目录, 与 spv 头同规则, 不在源码树生成); 生成的 .inc 加入
#     目标源列表, 由 ShaderManifest.cpp #include 消费。
#   * MANIFESTS: 着色器清单分组规格 "键:stem[,stem...]"(键 = 注册表键;
#     stem = "名字.阶段" 如 "blit:fullscreen.vert,blit.frag")。反射工具按
#     分组合并各阶段并生成对应 Generated<键>Manifest()。
#   * Debug 构建额外把六个 .spv 拷贝到可执行目录旁 shaders/ 子目录并按
#     热重载命名约定改名(<键>.<阶段>.spv), 使热重载可被演示验证;
#     Release 不拷贝(cmake/copy_shader_spv.cmake 内按 CONFIG 判断)。
#
# 调用约定: 一个 Target 只调用本函数一次(MANIFESTS 覆盖其全部着色器)。
# 工具 target 必须先于本函数调用在调用方目录定义(跨目录经全局 target 名
# + $<TARGET_FILE:...> 引用, CMake 自动建立构建顺序依赖)。

function(mirfak_configure_shaders Target ShaderSourceDir)
    cmake_parse_arguments(MIRFAK_SHADERS "" "REFLECT_TARGET" "MANIFESTS" ${ARGN})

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

    # 评审修复: 版本可见性 —— 跨机器 DXC 版本漂移会导致 SPIR-V/反射清单差异
    # (下载路径锁定 v1.9.2609 + SHA256, 见根 README; PATH 查找路径无锁定)。
    # 不阻断构建, 但配置日志可见版本, 便于诊断漂移。
    execute_process(COMMAND ${DXC_EXECUTABLE} --version
                    OUTPUT_VARIABLE _mirfak_dxc_version
                    ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
    message(STATUS "mirfak: 使用 DXC —— ${_mirfak_dxc_version}")

    set(_mirfak_generated_dir ${CMAKE_CURRENT_BINARY_DIR}/generated/shaders)
    file(MAKE_DIRECTORY ${_mirfak_generated_dir})
    # 评审修复: 加 CONFIGURE_DEPENDS —— 新增 .hlsl 不重跑 cmake 就不会被编译
    # (此前裸 GLOB, 新增着色器静默缺席, 清单校验报"未编译 stem"才暴露)。
    file(GLOB _mirfak_hlsl CONFIGURE_DEPENDS "${ShaderSourceDir}/*.hlsl")
    if(NOT _mirfak_hlsl)
        message(FATAL_ERROR "mirfak: 着色器目录无 .hlsl 源: ${ShaderSourceDir}")
    endif()

    set(_mirfak_headers "")
    set(_mirfak_all_spv "")
    set(_mirfak_stems "")   # 全部 "名字.阶段" stem(供 MANIFESTS 校验)
    foreach(_shader IN LISTS _mirfak_hlsl)
        # CMake ≥3.14 的 NAME_WE 剥最长扩展名("a.vert.hlsl"→"a"), 这里显式解析:
        # "scene_unlit.vert.hlsl" → "scene_unlit.vert" → 变量 "scene_unlit_vert"
        get_filename_component(_file "${_shader}" NAME)
        string(REGEX REPLACE "\\.hlsl$" "" _stem "${_file}")
        string(REPLACE "." "_" _var "${_stem}")
        list(APPEND _mirfak_stems ${_stem})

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
            COMMENT "Compiling ${_file} to SPIR-V (DXC, ${_profile})"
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
        list(APPEND _mirfak_all_spv ${_spv})
    endforeach()

    # ---- P2: SPIR-V 反射 → ShaderManifest.generated.inc(构建期工具) ----
    if(MIRFAK_SHADERS_REFLECT_TARGET)
        if(NOT TARGET ${MIRFAK_SHADERS_REFLECT_TARGET})
            message(FATAL_ERROR
                "mirfak: REFLECT_TARGET '${MIRFAK_SHADERS_REFLECT_TARGET}' 不是已定义 target"
                "(须在本函数调用前 add_executable)")
        endif()

        set(_manifest_inc ${_mirfak_generated_dir}/ShaderManifest.generated.inc)
        set(_reflect_args "")
        set(_copy_map "")   # 热重载拷贝表: "<源 spv>=<键>.<阶段>.spv"(仅 Debug 用)
        foreach(_group IN LISTS MIRFAK_SHADERS_MANIFESTS)
            string(REPLACE ":" ";" _kv "${_group}")
            list(LENGTH _kv _kvn)
            if(NOT _kvn EQUAL 2)
                message(FATAL_ERROR
                    "mirfak: MANIFESTS 条目格式须为 \"键:stem[,stem...]\", 现为: ${_group}")
            endif()
            list(GET _kv 0 _key)
            list(GET _kv 1 _stems)
            string(REPLACE "," ";" _stemlist "${_stems}")

            set(_paths "")
            foreach(_stem IN LISTS _stemlist)
                if(NOT _stem IN_LIST _mirfak_stems)
                    message(FATAL_ERROR
                        "mirfak: MANIFESTS 引用未编译的着色器 stem: ${_stem}(${_key})")
                endif()
                string(REPLACE "." "_" _var "${_stem}")
                list(APPEND _paths ${_mirfak_generated_dir}/${_var}.spv)
                # 热重载命名: <键>.<阶段>.spv(stem 的末段 = 阶段)。
                string(REGEX REPLACE "^.*\\." "" _stage "${_stem}")
                list(APPEND _copy_map "${_var}.spv=${_key}.${_stage}.spv")
            endforeach()
            list(APPEND _reflect_args --manifest ${_key} ${_paths})
        endforeach()

        add_custom_command(
            OUTPUT ${_manifest_inc}
            COMMAND $<TARGET_FILE:${MIRFAK_SHADERS_REFLECT_TARGET}>
                    --out ${_manifest_inc}
                    ${_reflect_args}
            DEPENDS ${_mirfak_all_spv} $<TARGET_FILE:${MIRFAK_SHADERS_REFLECT_TARGET}>
            COMMENT "Reflecting SPIR-V into ShaderManifest.generated.inc"
            VERBATIM
        )
        # .inc 加入源列表: 参与编译依赖(ShaderManifest.cpp #include 消费)。
        target_sources(${Target} PRIVATE ${_manifest_inc})

        # ---- P2: Debug 构建把 .spv 拷贝到可执行目录旁 shaders/(热重载演示) ----
        # Release 不拷贝(脚本按 $<CONFIG> 判断)。拷到 ${CMAKE_BINARY_DIR}/bin/shaders
        # 与根 CMakeLists 的 RUNTIME_OUTPUT_DIRECTORY 一致(多配置生成器会为
        # 可执行追加配置子目录, 目录设置方调用处可再调整 —— 演示约定)。
        add_custom_target(MirfakShaderSpvCopy ALL
            COMMAND ${CMAKE_COMMAND}
                    -DINPUT_DIR=${_mirfak_generated_dir}
                    -DOUTPUT_DIR=${CMAKE_BINARY_DIR}/bin/shaders
                    -DCONFIG=$<CONFIG>
                    "-DCOPY_MAP=${_copy_map}"
                    -P ${CMAKE_SOURCE_DIR}/cmake/copy_shader_spv.cmake
            DEPENDS ${_mirfak_all_spv}
            COMMENT "Copying hot-reload .spv next to the executable (Debug only)"
            VERBATIM)
    endif()

    # 编译产物先于目标源编译; 头路径暴露给目标内部源
    target_sources(${Target} PRIVATE ${_mirfak_headers})
    target_include_directories(${Target} PRIVATE ${_mirfak_generated_dir})
endfunction()
