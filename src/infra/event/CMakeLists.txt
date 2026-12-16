
# Event — 事件总线:SingleThreadEventBus / ThreadSafeEventBus 双总线 + EventSystem 注册中心。
# 零 RTTI;依赖 common + containers + memory(EngineAllocator)。
# OBJECT 库: 目标文件由伞形目标 Infra(共享库)整体打包, 不再独立归档。
add_library(InfraEvent OBJECT
        EventBus.cpp
        EventSystem.cpp
)

target_include_directories(InfraEvent PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraEvent PUBLIC cxx_std_23)

target_link_libraries(InfraEvent PUBLIC InfraCommon InfraContainers InfraMemory)
