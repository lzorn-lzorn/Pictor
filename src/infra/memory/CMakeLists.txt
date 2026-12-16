# InfraMemory — 高性能分片内存分配器(引擎管线 + 外部门面)。
# 公共面: infra/memory/MemoryAllocator.hpp (AllocatorFacade 统一入口)。
# 内部实现全部位于 impl/ 子目录, 外部只应包含根目录的 MemoryAllocator.hpp。
# 依赖 common(Basic/Exception)与 containers(MPMCQueue)。
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档.
add_library(InfraMemory OBJECT
    detail/MemoryAllocEngine.cpp
    detail/ThreadCache.cpp
    detail/CentralPool.cpp
    detail/PageAllocator.cpp
    detail/VirtualMemory.cpp
    detail/BootstrapAllocator.cpp
    detail/FreeList.cpp
    detail/MemSpan.cpp
    detail/MemoryVisibility.cpp
    detail/MetadataBudget.cpp
    detail/ScratchAllocator.cpp
)

# 用引擎分配器替换全局 operator new/delete(含对齐与 nothrow 变体)。
# 分配器元数据全部来自 BootstrapArena, 覆盖后无自递归; 关闭该选项时
# 覆盖层不编译, 程序沿用运行库默认实现.
option(PICTOR_MEM_OVERRIDE_GLOBAL_NEW "Replace global operator new/delete with the engine allocator" ON)

if(PICTOR_MEM_OVERRIDE_GLOBAL_NEW)
    target_sources(InfraMemory PRIVATE detail/StandardNewDelete.cpp)
    target_compile_definitions(InfraMemory PUBLIC INFRA_MEM_OVERRIDE_GLOBAL_NEW=1)
endif()

# Expose the src root so consumers include headers with the "infra/" prefix,
# e.g. #include <infra/memory/MemoryAllocator.hpp>.
target_include_directories(InfraMemory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)

# ---- H1: 调试/观测编译开关 ----
# 此前 MemoryCommon.hpp 的宏默认值(DEBUG_GUARDS/UAF_DETECTION/INTERNAL_BENCH_TIMING/
# CAPTURE_STACK 恒为 0)没有任何构建配置可达, 导致守卫头、quarantine/UAF 检测、
# MemoryTracker 与内部计时在包括 Debug 在内的所有构建里都是死代码, 对应宏门控
# 的测试用例从不编译. 本组选项把它们接入 CMake:
#   * PICTOR_MEM_DEBUG_GUARDS                      每分配守卫头 + 前后守卫 + poison;
#   * PICTOR_MEM_UAF_DETECTION                     quarantine 延迟释放 + UAF 扫描
#                                                 (依赖守卫头, 开启时自动联动);
#   * PICTOR_MEM_INTERNAL_BENCH_TIMING             分配器内部计时/计数;
#   * PICTOR_MEM_CAPTURE_STACK                     分配栈哈希(Win/Linux/macOS);
#   * PICTOR_MEM_DEBUG_INSTRUMENT_DEBUG_BUILDS     Debug 配置自动开启守卫+UAF,
#                                                 使调试语义进入常规回归.
# 定义经 PUBLIC 传播: 依赖 InfraMemory 的目标(含 InfraTests)与库看到同一组
# 开关 —— 头文件内的 inline constexpr 依赖同一宏, 混合配置会构成 ODR 违规.
option(PICTOR_MEM_DEBUG_GUARDS "Enable per-allocation debug guard headers and poison" OFF)
option(PICTOR_MEM_UAF_DETECTION "Enable quarantine-based use-after-free detection (forces guards)" OFF)
option(PICTOR_MEM_INTERNAL_BENCH_TIMING "Enable allocator-internal bench timing" OFF)
option(PICTOR_MEM_CAPTURE_STACK "Capture allocation stack ids" OFF)
option(PICTOR_MEM_DEBUG_INSTRUMENT_DEBUG_BUILDS "Enable guards+UAF automatically for Debug configurations" ON)
# ---- H2 内存安全加固 ----
option(PICTOR_MEM_GUARD_PAGES "Enable page-level guard pages around guarded/dedicated allocations" OFF)
option(PICTOR_MEM_RANDOM_CANARY "Enable per-process random-salt canary (forces guards)" OFF)
option(PICTOR_MEM_POINTER_ENCODING "Enable free-block next-pointer obfuscation (freelist hardening)" OFF)
# P1 验收: 元数据预算 OOM 注入测试钩子. 经 PUBLIC 定义同时传给库与测试,
# 保证头文件内 #if 门控的 inline 成员在所有 TU 中 ODR 一致.
option(PICTOR_MEM_METADATA_TEST_HOOKS "Enable MetadataBudget OOM-injection test hooks" OFF)

if(PICTOR_MEM_UAF_DETECTION AND NOT PICTOR_MEM_DEBUG_GUARDS)
    set(PICTOR_MEM_DEBUG_GUARDS ON CACHE BOOL "Enabled by PICTOR_MEM_UAF_DETECTION" FORCE)
    message(STATUS "InfraMemory: PICTOR_MEM_UAF_DETECTION requires PICTOR_MEM_DEBUG_GUARDS; enabled it.")
endif()

if(PICTOR_MEM_RANDOM_CANARY AND NOT PICTOR_MEM_DEBUG_GUARDS)
    set(PICTOR_MEM_DEBUG_GUARDS ON CACHE BOOL "Enabled by PICTOR_MEM_RANDOM_CANARY" FORCE)
    message(STATUS "InfraMemory: PICTOR_MEM_RANDOM_CANARY requires PICTOR_MEM_DEBUG_GUARDS; enabled it.")
endif()

# $<CONFIG:Debug> 同时覆盖单配置生成器(Ninja/CMAKE_BUILD_TYPE=Debug)与多配置
# 生成器(Visual Studio 的 Debug 配置).
target_compile_definitions(InfraMemory PUBLIC
    $<$<OR:$<BOOL:${PICTOR_MEM_DEBUG_GUARDS}>,$<AND:$<BOOL:${PICTOR_MEM_DEBUG_INSTRUMENT_DEBUG_BUILDS}>,$<CONFIG:Debug>>>:INFRA_MEM_ENABLE_DEBUG_GUARDS=1>
    $<$<OR:$<BOOL:${PICTOR_MEM_UAF_DETECTION}>,$<AND:$<BOOL:${PICTOR_MEM_DEBUG_INSTRUMENT_DEBUG_BUILDS}>,$<CONFIG:Debug>>>:INFRA_MEM_ENABLE_UAF_DETECTION=1>
    $<$<BOOL:${PICTOR_MEM_INTERNAL_BENCH_TIMING}>:INFRA_MEM_ENABLE_INTERNAL_BENCH_TIMING=1>
    $<$<BOOL:${PICTOR_MEM_CAPTURE_STACK}>:INFRA_MEM_CAPTURE_STACK=1>
    $<$<BOOL:${PICTOR_MEM_METADATA_TEST_HOOKS}>:INFRA_MEM_METADATA_BUDGET_TEST_HOOKS=1>
    $<$<BOOL:${PICTOR_MEM_GUARD_PAGES}>:INFRA_MEM_ENABLE_GUARD_PAGES=1>
    $<$<BOOL:${PICTOR_MEM_RANDOM_CANARY}>:INFRA_MEM_ENABLE_RANDOM_CANARY=1>
    $<$<BOOL:${PICTOR_MEM_POINTER_ENCODING}>:INFRA_MEM_ENABLE_POINTER_ENCODING=1>
)

# 依赖解耦: 内存模块只使用 containers 的 MPMCQueue(无锁队列原语层 InfraQueue),
# 不再反向依赖 InfraContainers(哈希表默认分配器 EngineAllocator 位于本模块,
# 与容器互链会构成双向依赖).
target_link_libraries(InfraMemory PUBLIC InfraCommon InfraQueue)
target_compile_features(InfraMemory PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraMemory PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraMemory PRIVATE -Wall -Wextra)
endif()
