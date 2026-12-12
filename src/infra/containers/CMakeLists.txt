# InfraQueue — 无锁队列原语层(仅 MPMCQueue.hpp), 不依赖 InfraMemory:
# 供 InfraMemory 直接使用, 打破 containers↔memory 的双向链接依赖
# (队列只依赖标准库与 InfraCommon 公共基础).
add_library(InfraQueue INTERFACE
        MPMCQueue.hpp
)

target_include_directories(InfraQueue INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraQueue INTERFACE cxx_std_23)
target_link_libraries(InfraQueue INTERFACE InfraCommon)

add_library(InfraContainers INTERFACE
        LinkedHashTable.hpp
        FlatHashTable.hpp
        Any.hpp
        IntrusiveRBTree.hpp
        detail/HashTableCommon.hpp
)

target_include_directories(InfraContainers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraContainers INTERFACE cxx_std_23)

# FlatHashTable 的默认分配器 EngineAllocator 实现在 InfraMemory: 经 PUBLIC
# 传播链接依赖, 单独链接 InfraContainers 的消费者在链接期即可获得实现
# (此前缺失该传播, 消费者可能到链接期才失败). 内存模块反向仅依赖 InfraQueue.
target_link_libraries(InfraContainers INTERFACE InfraQueue InfraCommon InfraMath InfraMemory)
