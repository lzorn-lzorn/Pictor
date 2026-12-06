# InfraTask — 现代任务系统: C++20 协程 Task、work-stealing 线程池、
# 任务依赖图内核(TaskGraph)、结构化并发(TaskScope/ParallelFor)与
# 可观测性(TraceRing/PerWorkerStats)。
# 依赖 common(Basic/Exception)、containers(MPMCQueue)、memory(AllocatorFacade)。
add_library(InfraTask STATIC
    detail/WorkerPool.cpp
    detail/TaskGraph.cpp
    detail/TaskSmoke.cpp
)

# Expose the src root so consumers include headers with the "infra/" prefix,
# e.g. #include <infra/task/Task.hpp>.
target_include_directories(InfraTask PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_link_libraries(InfraTask PUBLIC InfraCommon InfraContainers InfraMemory)
target_compile_features(InfraTask PUBLIC cxx_std_23)

if(MSVC)
    target_compile_options(InfraTask PRIVATE /W4 /utf-8)
else()
    target_compile_options(InfraTask PRIVATE -Wall -Wextra)
endif()
