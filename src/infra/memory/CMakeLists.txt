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
