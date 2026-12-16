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
