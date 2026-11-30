# InfraMemory — 高性能分片内存分配器(引擎管线 + 外部门面)。
# 公共面: infra/memory/MemoryAllocator.hpp (AllocatorFacade 统一入口)。
# 内部实现全部位于 detail/ 子目录, 外部只应包含根目录的 MemoryAllocator.hpp。
# 依赖 common(Basic/Exception)与 containers(MPMCQueue)。
add_library(InfraMemory STATIC
    detail/MemoryAllocEngine.cpp
    detail/ThreadCache.cpp
    detail/CentralPool.cpp
    detail/PageAllocator.cpp
    detail/VirtualMemory.cpp
    detail/BootstrapAllocator.cpp
    detail/FreeList.cpp
    detail/MemSpan.cpp
    detail/MemoryVisibility.cpp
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

target_link_libraries(InfraMemory PUBLIC InfraCommon InfraContainers)
target_compile_features(InfraMemory PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraMemory PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraMemory PRIVATE -Wall -Wextra)
endif()
