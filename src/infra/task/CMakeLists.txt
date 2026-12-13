# InfraTask — 现代任务系统: C++20 协程 Task、work-stealing 线程池、
# 任务依赖图内核(TaskGraph)、协程数据流图(FlowGraph)、有栈协程(Fiber)、
# 结构化并发(TaskScope/ParallelFor)与统一入口(TaskSystem)。
# 依赖 common(Basic/Exception)、containers(MPMCQueue)、memory(AllocatorFacade)。
#
# Fiber 后端: 复用 vendor/context(boost.context)的 fcontext 汇编移植层,
# 不引入 boost 头文件/库依赖 —— 仅按平台编译对应的汇编源:
#   * MSVC x64    → *_x86_64_ms_pe_masm.asm(ml64)
#   * GCC/Clang   → *_x86_64_sysv_elf_gas.S(gas, assembler-with-cpp)
#   * 其它平台扩展: 仿照下述分支追加对应 asm 源即可.
add_library(InfraTask STATIC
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
    set(BOOST_CONTEXT_GAS_SOURCES
        vendor/context/src/asm/make_x86_64_sysv_elf_gas.S
        vendor/context/src/asm/jump_x86_64_sysv_elf_gas.S
    )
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
