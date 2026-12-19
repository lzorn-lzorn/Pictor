# InfraTask — 现代任务系统: C++20 协程 Task、work-stealing 线程池、
# 任务依赖图内核(TaskGraph)、协程数据流图(FlowGraph)、有栈协程(Fiber)、
# 结构化并发(TaskScope/ParallelFor)与统一入口(TaskSystem)。
# 依赖 common(Basic/Exception)、containers(MPMCQueue)、memory(AllocatorFacade)。
#
# Fiber 后端: 复用 vendor/context(boost.context)的 fcontext 汇编移植层,
# 不引入 boost 头文件/库依赖 —— 仅按平台编译对应的汇编源:
#   * MSVC x64        → *_x86_64_ms_pe_masm.asm(ml64)
#   * Apple arm64/x64 → *_arm64_aapcs_macho_gas.S / *_x86_64_sysv_macho_gas.S
#   * Linux/ELF       → *_arm64_aapcs_elf_gas.S / *_x86_64_sysv_elf_gas.S
#   * 其它平台扩展: 仿照下述分支追加对应 asm 源即可.
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档.
add_library(InfraTask OBJECT
    impl/WorkerPool.cpp
    impl/TaskGraph.cpp
    impl/FlowGraph.cpp
    impl/TaskSystem.cpp
    impl/TaskSmoke.cpp
)

if(MSVC)
    # ml64 解析兜底: 正常流程(MSVC + vcvars / CLion)下 CMake 会从 PATH 把
    # CMAKE_ASM_MASM_COMPILER 解析为绝对路径; 但 clang-cl 工具链或未加载
    # vcvars 的环境里它只是裸名 "ml64", 构建期 CreateProcess 直接失败。
    # 这里提前解析: PATH 找不到时用 vswhere 定位 VS 安装目录里的 ml64.exe;
    # 已解析为绝对路径的情况(MSVC 主流程)完全不受影响。
    if(NOT CMAKE_ASM_MASM_COMPILER OR NOT IS_ABSOLUTE "${CMAKE_ASM_MASM_COMPILER}")
        find_program(_PICTOR_ML64 NAMES ml64 ml64.exe)
        if(_PICTOR_ML64)
            set(CMAKE_ASM_MASM_COMPILER "${_PICTOR_ML64}" CACHE FILEPATH "MASM assembler" FORCE)
        elseif(WIN32)
            find_program(_PICTOR_VSWHERE NAMES vswhere
                HINTS "$ENV{ProgramFiles\(x86\)}/Microsoft Visual Studio/Installer"
                      "$ENV{ProgramFiles}/Microsoft Visual Studio/Installer")
            if(_PICTOR_VSWHERE)
                execute_process(COMMAND "${_PICTOR_VSWHERE}" -latest -property installationPath
                    OUTPUT_VARIABLE _PICTOR_VS_ROOT
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
                if(_PICTOR_VS_ROOT)
                    file(GLOB _PICTOR_ML64_CANDIDATES "${_PICTOR_VS_ROOT}/VC/Tools/MSVC/*/bin/Hostx64/x64/ml64.exe")
                    if(_PICTOR_ML64_CANDIDATES)
                        list(GET _PICTOR_ML64_CANDIDATES 0 _PICTOR_ML64)
                        set(CMAKE_ASM_MASM_COMPILER "${_PICTOR_ML64}" CACHE FILEPATH "MASM assembler" FORCE)
                    endif()
                endif()
            endif()
        endif()
        if(NOT CMAKE_ASM_MASM_COMPILER OR NOT IS_ABSOLUTE "${CMAKE_ASM_MASM_COMPILER}")
            message(FATAL_ERROR
                "InfraTask: 找不到 MASM 汇编器 ml64.exe。请在 \"Developer Command Prompt\" "
                "(vcvars64) 中重新配置, 或通过 -DCMAKE_ASM_MASM_COMPILER=<path-to-ml64.exe> 指定。")
        endif()
    endif()
    enable_language(ASM_MASM)
    set(BOOST_CONTEXT_MASM_SOURCES
        vendor/context/src/asm/make_x86_64_ms_pe_masm.asm
        vendor/context/src/asm/jump_x86_64_ms_pe_masm.asm
    )
    set_source_files_properties(${BOOST_CONTEXT_MASM_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/nologo")
    target_sources(InfraTask PRIVATE ${BOOST_CONTEXT_MASM_SOURCES})
    # 静态链接: BOOST_CONTEXT_EXPORT 置空(PROC 属性展开为空)
    target_compile_definitions(InfraTask PRIVATE "BOOST_CONTEXT_EXPORT=")
else()
    enable_language(ASM)
    # boost.context 按平台/架构各有一套 GAS 汇编: Apple 用 Mach-O 变体,
    # Linux 等 ELF 平台用 sysv 变体; 文件名分别以 x86_64 / arm64 标注 ABI.
    if(APPLE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
            set(BOOST_CONTEXT_GAS_SOURCES
                vendor/context/src/asm/make_arm64_aapcs_macho_gas.S
                vendor/context/src/asm/jump_arm64_aapcs_macho_gas.S
            )
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
            set(BOOST_CONTEXT_GAS_SOURCES
                vendor/context/src/asm/make_x86_64_sysv_macho_gas.S
                vendor/context/src/asm/jump_x86_64_sysv_macho_gas.S
            )
        else()
            message(FATAL_ERROR "InfraTask: unsupported Apple architecture '${CMAKE_SYSTEM_PROCESSOR}'.")
        endif()
    else()
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
            set(BOOST_CONTEXT_GAS_SOURCES
                vendor/context/src/asm/make_x86_64_sysv_elf_gas.S
                vendor/context/src/asm/jump_x86_64_sysv_elf_gas.S
            )
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
            set(BOOST_CONTEXT_GAS_SOURCES
                vendor/context/src/asm/make_arm64_aapcs_elf_gas.S
                vendor/context/src/asm/jump_arm64_aapcs_elf_gas.S
            )
        else()
            message(FATAL_ERROR "InfraTask: unsupported architecture '${CMAKE_SYSTEM_PROCESSOR}'.")
        endif()
    endif()
    set_source_files_properties(${BOOST_CONTEXT_GAS_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-x;assembler-with-cpp")
    target_sources(InfraTask PRIVATE ${BOOST_CONTEXT_GAS_SOURCES})
endif()

# Expose the src root so consumers include headers with the "infra/" prefix,
# e.g. #include <infra/task/Task.hpp>.
target_include_directories(InfraTask PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_link_libraries(InfraTask PUBLIC InfraCommon InfraContainers InfraMemory)
target_compile_features(InfraTask PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraTask PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4>
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
else()
    target_compile_options(InfraTask PRIVATE -Wall -Wextra)
endif()
